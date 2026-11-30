#include "bandpaper.hpp"

#include <cstring>

namespace {

struct MediaInfo {
    int wMm10;      // width in tenths of a millimetre
    int hMm10;
    int wPt;        // PostScript points
    int hPt;
    const char *pwgName;
};

const MediaInfo kMedia[BandPaper::PAGE_COUNT] = {
    {2159, 2794, 612, 792, "na_letter_8.5x11in"},
    {2100, 2970, 595, 842, "iso_a4_210x297mm"},
};

// Platen left margin in 1440 dpi grid units. Must equal Page::kOriginX of
// the vendored desktop bitmap; inlined so the firmware needs no page.cpp.
const int kOriginX = ((1440 * 85 / 10) - (1440 * 8)) / 2;  // 360

int divRound(int num, int den) { return (num + den / 2) / den; }

}  // namespace

bool BandPaper::validParams(const Params &p) {
    if (p.dpi < 72 || p.dpi > 1440) return false;
    if (p.size < PAGE_LETTER || p.size >= PAGE_COUNT) return false;
    if (p.rollback < 0 || p.ringSlots < p.rollback * 2 + 2) return false;
    return true;
}

int BandPaper::widthPx(const Params &p) {
    return divRound(kMedia[p.size].wMm10 * p.dpi, 254);
}

int BandPaper::heightPx(const Params &p) {
    return divRound(kMedia[p.size].hMm10 * p.dpi, 254);
}

int BandPaper::bytesPerLine(const Params &p) {
    // Storage BPL: every plane (mono: plane 0 = black) is one packed
    // 1bpp row, MSB-first.  The wire is wider — sgray_8 / srgb24 bytes
    // per pixel — and JobStream expands plane bits to pixels on send.
    return (widthPx(p) + 7) / 8;
}

size_t BandPaper::arenaBytes(const Params &p) {
    size_t planes = p.color ? 4 : 1;
    return sizeof(int32_t) * static_cast<size_t>(p.ringSlots) +
           planes * static_cast<size_t>(bytesPerLine(p)) * p.ringSlots;
}

bool BandPaper::init(const Params &p, uint8_t *arena, size_t arenaSize) {
    if (!validParams(p)) return false;
    if (!arena || arenaSize < arenaBytes(p)) return false;

    p_ = p;
    bpl_ = bytesPerLine(p);
    rowBytes_ = bpl_ * (p_.color ? 4 : 1);
    widthPx_ = widthPx(p);
    heightPx_ = heightPx(p);
    int elevenIn = 11 * p.dpi;  // the desktop bitmap's 11 in height clamp
    drawH_ = heightPx_ < elevenIn ? heightPx_ : elevenIn;

    slotRow_ = reinterpret_cast<int32_t *>(arena);
    store_ = arena + sizeof(int32_t) * static_cast<size_t>(p.ringSlots);

    reset();
    return true;
}

void BandPaper::reset() {
    for (int i = 0; i < p_.ringSlots; i++) slotRow_[i] = -1;
    pageBase_ = 0;
    maxRow_ = 0;
    frontier_ = 0;
    curDirty_ = false;
    printed_ = false;
    qHead_ = qTail_ = qCount_ = 0;
    totalClosed_ = 0;
    droppedPages_ = 0;
    droppedInk_ = 0;
    streamOpen_ = false;
    openStream_ = false;
    streamCursor_ = 0;
    curPageEnd_ = 0;
    freedMark_ = 0;
}

void BandPaper::ink(int x, int y, int w, int h, unsigned planes) {
    planes &= 15u;
    if (w > 0 && h > 0 && planes != 0) {
        // gs2_job marks the page dirty for any painted rect, even one that
        // clips away entirely or, in mono mode, carries only colour planes.
        printed_ = true;
        curDirty_ = true;
    }
    if (w <= 0 || h <= 0) return;

    unsigned mask;
    if (p_.color) {
        mask = planes;
    } else {
        // A monochrome head inks for any colour.
        mask = planes ? 8u : 0u;
    }
    if (mask == 0) return;

    // Edge mapping identical to Page::fill when the dpi divides 1440:
    // integer divide by the scale, truncated, then clamped. Truncation
    // toward zero matches the vendored Page so both sides agree even for
    // negative coordinates. For non-divisor resolutions (e.g. 300, the
    // only one this network printer accepts) the ratio is fractional, so
    // use a coverage mapping: a pixel is inked if any 1440 dot of the run
    // lands in it. Left/top edges truncate; right/bottom edges extend to
    // the pixel containing the last dot, preserving hairline strokes.
    int x0, y0, x1, y1;
    if (1440 % p_.dpi == 0) {
        int scale = 1440 / p_.dpi;
        x0 = (x + kOriginX) / scale;
        y0 = y / scale;
        x1 = (x + kOriginX + w) / scale;
        y1 = (y + h) / scale;
    } else {
        x0 = (x + kOriginX) * p_.dpi / 1440;
        y0 = y * p_.dpi / 1440;
        x1 = ((x + kOriginX + w - 1) * p_.dpi) / 1440 + 1;
        y1 = ((y + h - 1) * p_.dpi) / 1440 + 1;
    }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > widthPx_) x1 = widthPx_;
    if (y1 > drawH_) y1 = drawH_;
    if (x0 >= x1 || y0 >= y1) return;

    // Horizontal bit run, computed once for the rectangle.
    int runByte0 = x0 >> 3;
    int runBytes = ((x1 - 1) >> 3) - runByte0 + 1;

    int32_t r0 = pageBase_ + y0;
    int32_t r1 = pageBase_ + y1;

    for (unsigned plane = 0; plane < 4; plane++) {
        if (!(mask & (1u << plane))) continue;
        int storagePlane = p_.color ? static_cast<int>(plane) : 0;

        for (int32_t r = r0; r < r1; r++) {
            if (r < frontier_) {
                // Backfeed reached past the commit frontier; cannot rewrite
                // a row that may already be transmitted.
                droppedInk_++;
                continue;
            }
            int slot = static_cast<int>(r % p_.ringSlots);
            if (slotRow_[slot] != r) {
                if (slotRow_[slot] >= 0) {
                    // Stale row not yet streamed out; ring too small.
                    droppedInk_++;
                    continue;
                }
                slotRow_[slot] = r;
                std::memset(rowSlot(slot), 0, static_cast<size_t>(rowBytes_));
            }
            uint8_t *d = rowSlot(slot) + static_cast<size_t>(storagePlane) * bpl_;

            // OR the [x0,x1) bit span into the row, bit 7 leftmost.
            int xx = x0;
            int b = runByte0;
            for (int i = 0; i < runBytes; i++) {
                int byteStart = b << 3;
                int lo = xx > byteStart ? xx - byteStart : 0;
                int hi = byteStart + 8 < x1 ? 8 : x1 - byteStart;
                for (int k = lo; k < hi; k++)
                    d[b] = static_cast<uint8_t>(d[b] | (1u << (7 - k)));
                b++;
                xx = byteStart + 8;
            }
        }
    }

    if (r1 > maxRow_) {
        maxRow_ = r1;
        int32_t f = maxRow_ - p_.rollback;
        if (f > frontier_) frontier_ = f;
    }
}

void BandPaper::closePage() {
    int32_t end = pageBase_ + heightPx_;
    if (openStream_) {
        // The streamer already took this page while it was open; closing
        // it just lets the rest (now final) flow out.
        openStream_ = false;
    } else if (qCount_ < kQueueCap) {
        qEnd_[qTail_] = end;
        qTail_ = (qTail_ + 1) % kQueueCap;
        qCount_++;
    } else {
        // Pathological form-feed spam while the network is wedged.
        droppedPages_++;
    }
    if (frontier_ < end) frontier_ = end;
    totalClosed_++;
    pageBase_ = end;
    curDirty_ = false;
}

void BandPaper::formFeed() { closePage(); }

void BandPaper::finish() {
    // gs2_job_finish(): push the open page when it is dirty, or when the
    // job produced no page at all.
    if (curDirty_ || totalClosed_ == 0) closePage();
}

bool BandPaper::streamStart() {
    if (streamOpen_) return false;
    if (qCount_ > 0) {
        curPageEnd_ = qEnd_[qHead_];
        qHead_ = (qHead_ + 1) % kQueueCap;
        qCount_--;
        streamCursor_ = curPageEnd_ - heightPx_;
        streamOpen_ = true;
        return true;
    }
    if (curDirty_ && !openStream_) {
        // Open page with ink: stream it live.  Rows past the frontier are
        // not ready, so nothing unfinished is ever handed off.
        curPageEnd_ = pageBase_ + heightPx_;
        streamCursor_ = pageBase_;
        streamOpen_ = true;
        openStream_ = true;
        return true;
    }
    return false;
}

bool BandPaper::rowReady() const {
    if (!streamOpen_) return false;
    int32_t limit = frontier_ < curPageEnd_ ? frontier_ : curPageEnd_;
    return streamCursor_ < limit;
}

bool BandPaper::nextRow(Row *out) {
    if (!rowReady()) return false;
    int32_t r = streamCursor_++;
    int slot = static_cast<int>(r % p_.ringSlots);
    if (slotRow_[slot] == r) {
        out->data = rowSlot(slot);
        out->blank = false;
    } else {
        out->data = nullptr;
        out->blank = true;
    }
    return true;
}

void BandPaper::noteStreamed(int n) {
    for (int i = 0; i < n; i++) {
        if (freedMark_ >= streamCursor_) break;
        int slot = static_cast<int>(freedMark_ % p_.ringSlots);
        if (slotRow_[slot] == freedMark_) slotRow_[slot] = -1;
        freedMark_++;
    }
}

void BandPaper::compositeSrgb24(const uint8_t *planes, int bpl, int widthPx,
                                uint8_t *rgb) {
    const uint8_t *py = planes, *pm = planes + bpl, *pc = planes + 2 * bpl,
                  *pk = planes + 3 * bpl;
    int x = 0;
    for (int b = 0; b < bpl && x < widthPx; b++) {
        const uint8_t y = py[b], m = pm[b], c = pc[b], k = pk[b];
        for (int bit = 0; bit < 8 && x < widthPx; bit++, x++) {
            const uint8_t mask = static_cast<uint8_t>(0x80 >> bit);
            *rgb++ = (k | c) & mask ? 0 : 255;
            *rgb++ = (k | m) & mask ? 0 : 255;
            *rgb++ = (k | y) & mask ? 0 : 255;
        }
    }
}
