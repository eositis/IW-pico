#include "pwg.hpp"

#include <cstring>

namespace pwg {

namespace {

// Network byte order helpers.
void put32(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

void putStr(uint8_t *dst, size_t cap, const char *s) {
    if (!s) return;
    size_t n = std::strlen(s);
    if (n > cap - 1) n = cap - 1;
    std::memcpy(dst, s, n);  // rest already zero
}

void putFloat(uint8_t *out, float v) {
    uint32_t u;
    std::memcpy(&u, &v, sizeof u);  // IEEE-754 bits, stored big-endian
    put32(out, u);
}

// Field offsets in cups_page_header2_t / PWG 5102.4 Table 1.
enum : int {
    kMediaClass = 0,        // char[64]
    kCutMedia = 268,
    kDuplex = 272,
    kXResolution = 276,
    kYResolution = 280,
    kImagingBBoxLeft = 284,   // unsigned ImagingBoundingBox[0..3], points
    kImagingBBoxBottom = 288,
    kImagingBBoxRight = 292,
    kImagingBBoxTop = 296,
    kNumCopies = 340,
    kOrientation = 344,
    kPageWidth = 352,
    kPageLength = 356,
    kTumble = 368,
    kImageWidth = 372,
    kImageLength = 376,
    kBitsPerColor = 384,
    kBitsPerPixel = 388,
    kBytesPerLine = 392,
    kColorOrder = 396,
    kColorSpace = 400,
    kCompression = 404,
    kNumColors = 420,
    kCupsPageSizeW = 428,    // float cupsPageSize[0..1], points
    kCupsPageSizeH = 432,
    kCupsBBoxLeft = 436,     // float cupsImagingBBox[0..3], points
    kCupsBBoxBottom = 440,
    kCupsBBoxRight = 444,
    kCupsBBoxTop = 448,
    kTotalPageCount = 452,   // cupsInteger[0]
    kCrossFeedTransform = 456,  // cupsInteger[1]
    kFeedTransform = 460,    // cupsInteger[2]
    kImageBoxLeft = 464,     // cupsInteger[3]
    kImageBoxTop = 468,      // cupsInteger[4]
    kImageBoxRight = 472,    // cupsInteger[5]
    kImageBoxBottom = 476,   // cupsInteger[6]
    kAlternatePrimary = 480, // cupsInteger[7]
    kPageSizeName = 1732     // char[64], end of struct
};

}  // namespace

void putSync(uint8_t out[4]) { put32(out, 0x52615332u); }

int buildPageHeader(uint8_t out[kHeaderLen], const PageGeom &g) {
    std::memset(out, 0, kHeaderLen);

    putStr(out + kMediaClass, 64, "PwgRaster");
    putStr(out + kPageSizeName, 64, g.mediaName);

    // Mono ships as sgray_8 (8-bit luminance), not black_1: PWG inkjet
    // endpoints advertise pwg-raster-document-type-supported =
    // {sgray_8, srgb_8} only (probed on the EPSON ET-4850); a 1bpp
    // stream invites client-error-not-possible.
    const uint32_t bpp = g.color ? 24u : 8u;

    put32(out + kCutMedia, 0);                 // None
    put32(out + kDuplex, 0);                   // None
    put32(out + kXResolution, static_cast<uint32_t>(g.dpi));
    put32(out + kYResolution, static_cast<uint32_t>(g.dpi));
    // ImagingBoundingBox in PostScript points (left, bottom, right, top):
    // the proven-printed stream carried the full page box here rather
    // than zeros; mirror it exactly for the printer's preflight.
    put32(out + kImagingBBoxLeft, 0);
    put32(out + kImagingBBoxBottom, 0);
    put32(out + kImagingBBoxRight, static_cast<uint32_t>(g.widthPt));
    put32(out + kImagingBBoxTop, static_cast<uint32_t>(g.heightPt));
    put32(out + kNumCopies, 1);
    put32(out + kOrientation, 0);              // default portrait
    put32(out + kPageWidth, static_cast<uint32_t>(g.widthPt));
    put32(out + kPageLength, static_cast<uint32_t>(g.heightPt));
    put32(out + kTumble, 0);
    put32(out + kImageWidth, static_cast<uint32_t>(g.widthPx));
    put32(out + kImageLength, static_cast<uint32_t>(g.heightPx));
    put32(out + kBitsPerColor, 8u);  // both formats are 8 bits/component
    put32(out + kBitsPerPixel, bpp);
    put32(out + kBytesPerLine,
          static_cast<uint32_t>((g.widthPx * static_cast<int>(bpp) + 7) / 8));
    put32(out + kColorOrder, 0);               // chunked
    put32(out + kColorSpace, g.color ? 19u : 18u);  // SRGB : SW (sgray)
    put32(out + kCompression, 0);  // CUPS sends PWG jobs uncompressed on
                                   // the wire; rows still carry PackBits
                                   // runs and row-repeat prefixes
    put32(out + kNumColors, g.color ? 3u : 1u);
    putFloat(out + kCupsPageSizeW, static_cast<float>(g.widthPt));
    putFloat(out + kCupsPageSizeH, static_cast<float>(g.heightPt));
    putFloat(out + kCupsBBoxLeft, 0.f);
    putFloat(out + kCupsBBoxBottom, 0.f);
    putFloat(out + kCupsBBoxRight, static_cast<float>(g.widthPt));
    putFloat(out + kCupsBBoxTop, static_cast<float>(g.heightPt));

    // One page per IPP job; identity transforms; full-frame image box;
    // AlternatePrimary = None. Mirrors _cupsRasterWriteHeader2().
    put32(out + kTotalPageCount, 1);
    put32(out + kCrossFeedTransform, 1);
    put32(out + kFeedTransform, 1);
    put32(out + kImageBoxLeft, 0);
    put32(out + kImageBoxTop, 0);
    put32(out + kImageBoxRight, static_cast<uint32_t>(g.widthPx));
    put32(out + kImageBoxBottom, static_cast<uint32_t>(g.heightPx));
    put32(out + kAlternatePrimary, 0x00ffffffu);

    return kHeaderLen;
}

bool RowEncoder::begin(Sink *sink, int bytesPerLine, int bpp, uint8_t *scratch) {
    if (!sink || bytesPerLine <= 0 || (bpp != 1 && bpp != 3) || !scratch)
        return false;
    sink_ = sink;
    bpl_ = bytesPerLine;
    bpp_ = bpp;
    // First 2*bpl+8 bytes hold encoded output; the last bpl bytes hold the
    // previous row kept for the repeat comparison.
    scratch_ = scratch;
    prev_ = scratch + static_cast<size_t>(bytesPerLine) * 2 + 16;
    count_ = 0;
    have_ = false;
    return true;
}

// Encode the pending row run into scratch_ exactly like cups_raster_write():
// a row-repeat count byte, then modified PackBits over one row.
size_t RowEncoder::encodePending() {
    uint8_t *wptr = scratch_;
    *wptr++ = static_cast<uint8_t>(count_ - 1);

    const uint8_t *pend = prev_ + bpl_;
    const uint8_t *plast = pend - bpp_;
    const uint8_t *ptr = prev_;

    while (ptr < pend) {
        const uint8_t *start = ptr;
        ptr += bpp_;

        if (ptr == pend) {
            // Single pixel at the end of the row.
            *wptr++ = 0;
            std::memcpy(wptr, start, static_cast<size_t>(bpp_));
            wptr += bpp_;
        } else if (std::memcmp(start, ptr, static_cast<size_t>(bpp_)) == 0) {
            // Repeating pixel run, 2..128 pixels.
            unsigned c = 2;
            for (; c < 128 && ptr < plast; c++, ptr += bpp_)
                if (std::memcmp(ptr, ptr + bpp_, static_cast<size_t>(bpp_)) != 0)
                    break;
            *wptr++ = static_cast<uint8_t>(c - 1);
            std::memcpy(wptr, ptr, static_cast<size_t>(bpp_));
            wptr += bpp_;
            ptr += bpp_;
        } else {
            // Non-repeating run, 1..128 pixels.
            unsigned c = 1;
            for (; c < 128 && ptr < plast; c++, ptr += bpp_)
                if (std::memcmp(ptr, ptr + bpp_, static_cast<size_t>(bpp_)) == 0)
                    break;
            if (ptr >= plast && c < 128) {
                c++;
                ptr += bpp_;
            }
            *wptr++ = static_cast<uint8_t>(257 - c);
            std::memcpy(wptr, start, static_cast<size_t>(c) * bpp_);
            wptr += static_cast<size_t>(c) * bpp_;
        }
    }
    return static_cast<size_t>(wptr - scratch_);
}

bool RowEncoder::flushPending() {
    if (!have_) return true;
    size_t n = encodePending();
    if (!sink_->write(scratch_, n)) return false;
    have_ = false;
    count_ = 0;
    return true;
}

bool RowEncoder::row(const uint8_t *pixels) {
    if (have_) {
        if (std::memcmp(pixels, prev_, static_cast<size_t>(bpl_)) == 0) {
            // Same as the pending run; CUPS flushes once the repeat would
            // exceed 256 rows (prefix byte caps at 255 => count 256).
            if (count_ < 256) {
                count_++;
                return true;
            }
            if (!flushPending()) return false;
        } else {
            if (!flushPending()) return false;
        }
    }
    std::memcpy(prev_, pixels, static_cast<size_t>(bpl_));
    count_ = 1;
    have_ = true;
    return true;
}

bool RowEncoder::flush() { return flushPending(); }

}  // namespace pwg
