/* Regression test: a slow network must never cost ink.
 *
 * The firmware's byte pump stops feeding the ImageWriter decoder while
 * BandPaper::backpressured() is true.  The ring must therefore hold every
 * row that is still live: rows streamed-but-not-freed, plus the rollback
 * window that is final-less, plus one burst.  A check that ignored the
 * rollback window let ink land on slots still holding older rows (the
 * "only the top half of the characters" bug on a 512-slot ring at 300 dpi
 * once the document was ~10 lines long and the printer lagged).
 *
 * Method: feed the same long text document through a tiny ring with a slow
 * streamer, and through an oversized ring with an instant streamer.  The
 * streamed pixels must be identical and nothing may be dropped. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "iwcore/bandpaper.hpp"
#include "iwcore/imagewriter.hpp"

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                  \
        }                                                                \
    } while (0)

namespace {

std::string makeDoc(int lines) {
    std::string s;
    char buf[96];
    for (int i = 1; i <= lines; i++) {
        snprintf(buf, sizeof buf,
                 "%02d  catalog line gjpqy ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789\r\n",
                 i);
        s += buf;
    }
    s += "\x0c";
    return s;
}

struct Result {
    uint64_t hash;
    uint32_t dropped;
    long rows;
};

// Stream the doc.  `slow`: the streamer hands off one row every `slow`
// pump iterations (an underfed network); 0 means "as fast as possible".
Result run(int dpi, int ringSlots, int rollback, int slow,
           const std::string &doc) {
    BandPaper::Params p;
    p.dpi = dpi;
    p.size = BandPaper::PAGE_LETTER;
    p.color = false;
    p.ringSlots = ringSlots;
    p.rollback = rollback;
    std::vector<uint8_t> arena(BandPaper::arenaBytes(p));
    BandPaper band;
    if (!band.init(p, arena.data(), arena.size())) {
        printf("FAIL band init (%d slots)\n", ringSlots);
        failures++;
        return {0, 0, 0};
    }
    ImageWriter iw(&band);

    uint64_t h = 1469598103934665603ull;
    long rows = 0;
    auto stream = [&]() {
        if (!band.streamActive() && !band.streamStart())
            return;
        BandPaper::Row r;
        if (band.rowReady() && band.nextRow(&r)) {
            for (int i = 0; i < band.bytesPerLine(); i++) {
                uint8_t b = r.blank ? 0 : r.data[i];
                h = (h ^ b) * 1099511628211ull;
            }
            band.noteStreamed(1);
            rows++;
        }
        if (band.pageDone())
            band.streamEnd();
    };

    size_t off = 0;
    bool finished = false;
    long iter = 0;
    bool seenDrop = false;
    while (true) {
        // The firmware pump: up to 64 bytes per pass, backpressure checked
        // before *every* byte (main.cpp step 1).
        for (int n = 0; n < 64 && off < doc.size() &&
                        !band.backpressured(BandPaper::burstRowsFor(dpi));
             n++) {
            iw.write(reinterpret_cast<const uint8_t *>(doc.data()) + off, 1);
            off++;
        }
        if (off >= doc.size() && !finished) {
            iw.finish();
            band.finish();
            finished = true;
        }
        if (slow == 0) {
            for (int k = 0; k < 4; k++) stream();
        } else if (iter % slow == 0) {
            stream();
        }
        iter++;
        if (getenv("BP_DEBUG") && band.droppedInkRows() && !seenDrop) {
            seenDrop = true;
            printf("first drop: off=%zu live=%d occ=%d dropped=%u\n", off,
                   band.liveRows(), band.occupiedRows(), band.droppedInkRows());
        }
        if (finished && !band.streamable() && !band.streamActive())
            break;
        if (iter > 200000000L) {
            printf("FAIL: pump did not finish (deadlock?) off=%zu/%zu fin=%d "
                   "queued=%d active=%d live=%d occ=%d bp=%d\n",
                   off, doc.size(), (int)finished, band.pagesQueued(),
                   (int)band.streamActive(), band.liveRows(),
                   band.occupiedRows(), (int)band.backpressured(BandPaper::burstRowsFor(dpi)));
            failures++;
            break;
        }
    }
    return {h, band.droppedInkRows(), rows};
}

}  // namespace

int main() {
    const std::string doc = makeDoc(60);  // 60 lines * 50 rows >> 512

    // Reference: ring bigger than the page, instant streamer.
    Result ref = run(300, 4000, 255, 0, doc);
    CHECK(ref.dropped == 0);

    // The firmware's actual 300 dpi ring (512 slots, rollback 255), with a
    // streamer that lags the Apple II badly.
    for (int slow : {1, 3, 9, 40}) {
        Result r = run(300, 512, 255, slow, doc);
        if (r.dropped != 0 || r.hash != ref.hash)
            printf("slow=%d: dropped=%u hash %s\n", slow, r.dropped,
                   r.hash == ref.hash ? "same" : "DIFFERENT");
        CHECK(r.dropped == 0);
        CHECK(r.hash == ref.hash);
        CHECK(r.rows == ref.rows);
    }

    // High dpi leaves a ring too small for the whole burst allowance: feeding
    // must still make progress (limit floors at rollback+8), not stall.
    Result hi = run(720, 290, 144, 3, makeDoc(12));
    CHECK(hi.rows > 0);

    if (failures == 0)
        printf("band_backpressure_test: all passed\n");
    return failures ? 1 : 0;
}
