/* The sample and diagnostic sheets are text painted into a small row ring
 * (128 slots in color at 300 dpi, rollback 63) while a streamer empties it.
 * Each text line is ~38 rows on a 50-row pitch. A blank line moves the head
 * another 50 rows without inking, so the line after it lands 100 rows below
 * the last ink. The ring cannot hold that: those top rows hit slots that
 * still held unsent rows and were dropped ("the top of the letters is
 * missing").
 *
 * Method: paint the real sample text through the firmware's ring with a
 * slow streamer and compare the streamed pixels with a ring big enough to
 * hold the whole page. They must match and nothing may be dropped. A ring
 * that cannot carry blank lines leaves them out, so it is compared with the
 * same text minus its blank lines. */
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "iwcore/bandpaper.hpp"
#include "iwcore/imagewriter.hpp"
#include "iwcore/textsheet.hpp"

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                  \
        }                                                                \
    } while (0)

namespace {

const char *kSample =
    "IW-pico build 54\n"
    "by Elmars Ositis.\n"
    "additional contributors:\n"
    "SSC, a2pico networking - Oliver Schmidt\n"
    "gs2print - Jawaid Bazyar\n"
    "--------------------\n"
    "\n"
    "IW-pico self-test\n"
    "01234567890123456789012345678901234567890123456789"
    "012345678901234567890123456789\n"
    "The quick brown fox jumps over the lazy dog.\n"
    "abcdefghijklmnopqrstuvwxyz !@#$%^&*()\n";

std::string noBlanks(const std::string &s) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        size_t nl = s.find('\n', i);
        size_t end = nl == std::string::npos ? s.size() : nl;
        if (end > i)
            out += s.substr(i, end - i + 1);
        i = nl == std::string::npos ? s.size() : nl + 1;
    }
    return out;
}

struct Result {
    uint64_t hash = 0;
    uint32_t dropped = 0;
    long rows = 0;
    long inkRows = 0;
};

/* A streamer that hands off `perPump` rows each time it is run, like the
 * network taking rows a few at a time. */
struct Streamer {
    BandPaper *band;
    int perPump;
    uint64_t hash = 1469598103934665603ull;
    long rows = 0;
    long inkRows = 0;
    void pump() {
        for (int k = 0; k < perPump; k++) {
            if (!band->streamActive() && !band->streamStart())
                return;
            if (band->pageDone()) {
                band->streamEnd();
                continue;
            }
            BandPaper::Row r;
            if (!(band->rowReady() && band->nextRow(&r)))
                return;
            if (!r.blank) {
                inkRows++;
                for (int i = 0; i < band->bytesPerLine(); i++) {
                    hash = (hash ^ r.data[i]) * 1099511628211ull;
                }
            }
            band->noteStreamed(1);
            rows++;
        }
    }
};

BandPaper::Params params(int dpi, bool color, int ring, int rollback) {
    BandPaper::Params p;
    p.dpi = dpi;
    p.size = BandPaper::PAGE_LETTER;
    p.color = color;
    p.ringSlots = ring;
    p.rollback = rollback;
    return p;
}

Result finishAndDrain(BandPaper &band, Streamer &s) {
    for (long guard = 0; guard < 4000000; guard++) {
        s.pump();
        if (!band.streamable() && !band.streamActive())
            break;
    }
    Result r;
    r.hash = s.hash;
    r.dropped = band.droppedInkRows();
    r.rows = s.rows;
    r.inkRows = s.inkRows;
    return r;
}

/* The pacing before this fix: a sheet stalls only while the ring holds
 * more than a line plus 8 rows of margin, and blank lines are not
 * accounted for. Kept as a control: it must lose ink here. */
Result legacy(const char *txt, int dpi, bool color, int ring, int rollback,
              int perPump) {
    BandPaper::Params p = params(dpi, color, ring, rollback);
    std::vector<uint8_t> arena(BandPaper::arenaBytes(p));
    BandPaper band;
    band.init(p, arena.data(), arena.size());
    ImageWriter iw(&band);
    Streamer s{&band, perPump};
    int lineRows = dpi / 6 + 8;
    auto put = [&](const char *b, size_t n) {
        for (size_t i = 0; i < n; i++) {
            while (band.occupiedRows() + lineRows > band.ringSlots())
                s.pump();
            iw.write(reinterpret_cast<const uint8_t *>(b) + i, 1);
        }
    };
    const uint8_t esc_at[2] = {0x1b, '@'};
    iw.write(esc_at, 2);
    put("\r\n\r\n", 4);
    for (const char *q = txt; *q;) {
        const char *nl = strchr(q, '\n');
        size_t len = nl ? (size_t)(nl - q) : strlen(q);
        put(q, len);
        put("\r\n", 2);
        q = nl ? nl + 1 : q + len;
    }
    iw.write(reinterpret_cast<const uint8_t *>("\x0c"), 1);
    iw.finish();
    band.finish();
    return finishAndDrain(band, s);
}

Result paced(const std::string &txt, int dpi, bool color, int ring,
             int rollback, int perPump, int *waits = nullptr) {
    BandPaper::Params p = params(dpi, color, ring, rollback);
    std::vector<uint8_t> arena(BandPaper::arenaBytes(p));
    BandPaper band;
    band.init(p, arena.data(), arena.size());
    ImageWriter iw(&band);
    Streamer s{&band, perPump};
    int n = 0;
    iw_text_sheet(iw, band, txt.c_str(), [] { return true; },
                  [&](bool) {
                      n++;
                      s.pump();
                      return n < 4000000;
                  });
    if (waits)
        *waits = n;
    return finishAndDrain(band, s);
}

}  // namespace

int main() {
    const std::string sample = kSample;

    /* Reference: a ring that holds the whole page, so pacing is moot. */
    Result ref = paced(sample, 300, true, 4000, 255, 4);
    Result refFlat = paced(noBlanks(sample), 300, true, 4000, 255, 4);
    CHECK(ref.dropped == 0);
    CHECK(refFlat.dropped == 0);
    CHECK(ref.inkRows > 0);
    CHECK(ref.inkRows == refFlat.inkRows);

    /* Control: the old pacing on the firmware's color ring loses ink. */
    Result old = legacy(kSample, 300, true, 128, 63, 2);
    printf("old pacing: dropped=%u ink rows %ld (want %ld)\n", old.dropped,
           old.inkRows, ref.inkRows);
    CHECK(old.dropped > 0);

    /* The fix, at several streamer speeds, on the firmware's color ring.
     * It carries no blank line, so it matches the text without them. */
    for (int perPump : {1, 2, 5, 40}) {
        int waits = 0;
        Result r = paced(sample, 300, true, 128, 63, perPump, &waits);
        if (r.dropped != 0 || r.hash != refFlat.hash)
            printf("perPump=%d dropped=%u hash %s\n", perPump, r.dropped,
                   r.hash == refFlat.hash ? "same" : "DIFFERENT");
        CHECK(r.dropped == 0);
        CHECK(r.hash == refFlat.hash);
        CHECK(r.inkRows == refFlat.inkRows);
        CHECK(waits < 5000);  // a few streamer slices per line
    }

    /* Mono keeps 4x the slots (512, rollback 255): the blank line stays. */
    for (int perPump : {1, 3, 40}) {
        Result r = paced(sample, 300, false, 512, 255, perPump);
        Result monoRef = paced(sample, 300, false, 4000, 255, 4);
        CHECK(r.dropped == 0);
        CHECK(r.hash == monoRef.hash);
        CHECK(r.inkRows == ref.inkRows);
    }

    /* Runs of blank lines longer than the ring can carry are left out;
     * the text around them must still print whole. */
    {
        const std::string gaps =
            "first line\n\n\n\n\nsecond line\n\nthird line\nfourth line\n";
        Result a = paced(gaps, 300, true, 128, 63, 3);
        Result b = paced(noBlanks(gaps), 300, true, 4000, 255, 3);
        CHECK(a.dropped == 0);
        CHECK(a.hash == b.hash);
        /* A roomy ring keeps a few of them, still without loss. */
        Result m = paced(gaps, 300, false, 512, 255, 3);
        Result mRef = paced(gaps, 300, false, 6000, 255, 8);
        CHECK(m.dropped == 0);
        CHECK(m.hash != 0);
        CHECK(m.rows > 0);
        (void)mRef;
    }

    /* A long diagnostic-style listing, wrapped lines and blanks included. */
    {
        std::string doc;
        char buf[160];
        for (int i = 1; i <= 140; i++) {
            if (i % 9 == 0) {
                doc += "\n";
            } else if (i % 7 == 0) {
                snprintf(buf, sizeof buf,
                         "%03d media-supported: iso_a4_210x297mm,na_letter_"
                         "8.5x11in,na_legal_8.5x14in,na_index-4x6_4x6in,"
                         "na_5x7_5x7in\n", i);
                doc += buf;
            } else {
                snprintf(buf, sizeof buf, "%03d line gjpqy ABCDEFGH 0123456789\n", i);
                doc += buf;
            }
        }
        Result big = paced(noBlanks(doc), 300, true, 4000, 255, 8);
        Result small = paced(doc, 300, true, 128, 63, 3);
        CHECK(big.dropped == 0);
        CHECK(small.dropped == 0);
        CHECK(small.hash == big.hash);
        /* 600 dpi mono: a ring of 290 slots, no blank line. */
        Result hi = paced(sample, 600, false, 290, 144, 2);
        Result hiRef = paced(noBlanks(sample), 600, false, 6000, 255, 4);
        CHECK(hi.dropped == 0);
        CHECK(hi.hash == hiRef.hash);
    }

    /* The rollback lowered for the sheet is put back afterward. */
    {
        BandPaper::Params p = params(300, true, 128, 63);
        std::vector<uint8_t> arena(BandPaper::arenaBytes(p));
        BandPaper band;
        band.init(p, arena.data(), arena.size());
        ImageWriter iw(&band);
        Streamer s{&band, 4};
        iw_text_sheet(iw, band, "x\n", [] { return true; },
                      [&](bool) { s.pump(); return true; });
        CHECK(band.params().rollback == 63);
    }

    if (failures == 0)
        printf("sheet_ring_test: all passed\n");
    return failures ? 1 : 0;
}
