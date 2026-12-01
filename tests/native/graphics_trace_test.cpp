/* Graphics-band spacing (ESC T16 + ESC G strips, as bitmap-font printing
 * programs send them), the atGround() query that protects binary data from
 * the in-band ESC ~ S trigger, and the TraceLog event recorder. */
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "iwcore/imagewriter.hpp"
#include "iwcore/tracelog.hpp"

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                  \
        }                                                                \
    } while (0)

namespace {
struct Rec : Paper {
    std::set<int> tops;  // distinct ink y (1440 dpi dots)
    int calls = 0;
    void ink(int, int y, int, int, unsigned) override {
        tops.insert(y);
        calls++;
    }
    void formFeed() override {}
};

void put(ImageWriter &iw, const std::string &s) {
    iw.write(reinterpret_cast<const uint8_t *>(s.data()), s.size());
}

// One 8-pin strip: ESC G 0004 + 4 columns with the top pin set.
std::string strip() { return std::string("\x1b" "G0004\x01\x01\x01\x01", 10); }

// Band index of every ink dot: y / 160 (one ESC T16 line = 160 dots).
std::set<int> bands(const Rec &r) {
    std::set<int> b;
    for (int y : r.tops) b.insert(y / 160);
    return b;
}
}  // namespace

int main() {
    const std::set<int> want = {0, 1, 2};

    // CR LF after each strip (what the SSC firmware sends for CR with its
    // own LF-after-CR on): one band per strip.
    {
        Rec p;
        ImageWriter iw(&p);
        iw.setAutoLineFeed(true);  // firmware default (`autolf on`)
        put(iw, "\x1b" "T16");
        for (int i = 0; i < 3; i++) put(iw, strip() + "\r\n");
        iw.finish();
        CHECK(bands(p) == want);
    }
    // Same stream with auto-LF off in the engine.
    {
        Rec p;
        ImageWriter iw(&p);
        iw.setAutoLineFeed(false);
        put(iw, "\x1b" "T16");
        for (int i = 0; i < 3; i++) put(iw, strip() + "\r\n");
        iw.finish();
        CHECK(bands(p) == want);
    }
    // CR only, printer auto-LF.
    {
        Rec p;
        ImageWriter iw(&p);
        iw.setAutoLineFeed(true);  // firmware default (`autolf on`)
        put(iw, "\x1b" "T16");
        for (int i = 0; i < 3; i++) put(iw, strip() + "\r");
        iw.finish();
        CHECK(bands(p) == want);
    }
    // LF only (no CR).
    {
        Rec p;
        ImageWriter iw(&p);
        iw.setAutoLineFeed(true);  // firmware default (`autolf on`)
        put(iw, "\x1b" "T16");
        for (int i = 0; i < 3; i++) put(iw, strip() + "\n");
        iw.finish();
        CHECK(bands(p) == want);
    }
    // CR, then ESC T re-sent between strips, then LF.
    {
        Rec p;
        ImageWriter iw(&p);
        iw.setAutoLineFeed(true);  // firmware default (`autolf on`)
        for (int i = 0; i < 3; i++) put(iw, "\x1b" "T16" + strip() + "\r\x1b" "T16\n");
        iw.finish();
        CHECK(bands(p) == want);
    }

    // BeagleWrite, as captured from the card: CR+LF line ends and a bare CR
    // before each graphics block.  With auto-LF on, that CR must not feed.
    {
        Rec p;
        ImageWriter iw(&p);
        iw.setAutoLineFeed(true);
        put(iw, "\r\r\x1b" "T48\n");                       // down 480
        for (int i = 0; i < 3; i++) {
            put(iw, "\r\x1bp\x1b>" + strip());           // CR, ESC p, ESC >, ESC G
            put(iw, "\r\x1b" "T14\n");                    // CR, T14, LF
        }
        iw.finish();
        std::set<int> want2 = {480, 620, 760};
        CHECK(p.tops == want2);
        // A new page forgets the style: a CR-only program feeds again.
        iw.newPage();
        p.tops.clear();
        put(iw, strip() + "\r" + strip());
        iw.finish();
        CHECK(p.tops.size() == 2 && *p.tops.rbegin() == 140);
    }

    // A full-width, fully dense graphics line must be inked as it arrives,
    // not held until the CR (thousands of rects would exhaust the heap).
    {
        Rec p;
        ImageWriter iw(&p);
        put(iw, "\x1b" "G2000" + std::string(2000, '\xff'));
        CHECK(p.calls >= 2000 * 8 - 800);   // all but the last partial chunk
        iw.finish();
        CHECK(p.calls == 2000 * 8);         // and nothing lost or doubled
    }

    // atGround(): false while consuming ESC G data (a 0x1B byte there is
    // bitmap, not the start of a command), true again afterwards.
    {
        Rec p;
        ImageWriter iw(&p);
        iw.setAutoLineFeed(true);  // firmware default (`autolf on`)
        CHECK(iw.atGround());
        put(iw, "\x1b" "G0004");
        CHECK(!iw.atGround());
        put(iw, std::string("\x1b\x7e\x53\x01", 4));
        CHECK(iw.atGround());
        put(iw, "\x1b");
        CHECK(!iw.atGround());
    }

    // TraceLog records the decoder's view of a two-strip page.
    {
        Rec p;
        ImageWriter iw(&p);
        iw.setAutoLineFeed(true);  // firmware default (`autolf on`)
        TraceLog log;
        iw.setTrace([](void *c, char t, int a, int b) {
            static_cast<TraceLog *>(c)->record(t, a, b);
        }, &log);
        log.arm(true);
        put(iw, "\x1b" "T16");
        put(iw, strip() + "\r\n");
        put(iw, strip() + "\r\n");
        iw.finish();
        std::string all;
        log.dump([&](const char *line) { all += line; all += '\n'; });
        CHECK(all.find("T=16") != std::string::npos);
        CHECK(all.find("GFX[4*1]") != std::string::npos);
        CHECK(all.find("feed+160>y160") != std::string::npos);
        CHECK(all.find("feed+160>y320") != std::string::npos);
        CHECK(all.find("feed+160>y480") == std::string::npos);  // exactly two
    }
    if (failures == 0) printf("graphics_trace_test: all passed\n");
    return failures ? 1 : 0;
}
