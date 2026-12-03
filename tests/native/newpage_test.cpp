/* After the host closes a page (idle flush) the next print must start at
 * the top of a fresh page, not where the previous one stopped; a real form
 * feed and ordinary overflow must keep working as before. */
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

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
struct Rec : Paper {
    int pages = 0;       // formFeed() calls
    int minY = 1 << 30;  // topmost ink since last reset (1440 dpi dots)
    int maxY = 0;
    void ink(int, int y, int, int h, unsigned) override {
        minY = std::min(minY, y);
        maxY = std::max(maxY, y + h);
    }
    void formFeed() override { pages++; }
    void clearInk() { minY = 1 << 30; maxY = 0; }
};

void text(ImageWriter &iw, const std::string &s) {
    iw.write(reinterpret_cast<const uint8_t *>(s.data()), s.size());
}
}  // namespace

int main() {
    // 15 lines, then an idle-flush style close (finish + newPage).
    {
        Rec paper;
        ImageWriter iw(&paper);
        for (int i = 0; i < 15; i++) text(iw, "line of text\r\n");
        iw.finish();
        int deep = paper.maxY;
        CHECK(deep > 14 * 240 - 240);  // ~15 lines down (1/6" = 240 dots)
        iw.newPage();
        CHECK(paper.pages == 0);       // Paper side closes the page itself
        paper.clearInk();
        text(iw, "first line of page two\r\n");
        iw.finish();
        // It must land in the first line box (< 1/3"), not at line 16.
        CHECK(paper.minY < 480);
        CHECK(paper.maxY < 480);
    }
    // Pending CR/LF state must not leak into the new page.
    {
        Rec paper;
        ImageWriter iw(&paper);
        text(iw, "abc\r");      // CR with auto-LF pending, line not yet fed
        iw.finish();
        iw.newPage();
        paper.clearInk();
        text(iw, "top");
        iw.finish();
        CHECK(paper.minY < 480);
    }
    // A form feed still resets and reports a page; overflow still pages.
    {
        Rec paper;
        ImageWriter iw(&paper);
        text(iw, "x\r\n\x0c");
        CHECK(paper.pages == 1);
        paper.clearInk();
        text(iw, "after ff");
        iw.finish();
        CHECK(paper.minY < 480);
        for (int i = 0; i < 70; i++) text(iw, "y\r\n");  // past the 64-line form
        iw.finish();
        CHECK(paper.pages >= 2);
    }
    // 6 LPI text pages at 64 lines. The 64th line feed is the one that
    // crosses the form, so those 64 lines are on the first page and the
    // next line starts at the top of the next page. An ESC H that asks
    // for a full 11 in is clamped to the same length.
    {
        Rec paper;
        ImageWriter iw(&paper);
        for (int i = 0; i < 63; i++) text(iw, "line\r\n");
        iw.finish();
        CHECK(paper.pages == 0);
        text(iw, "line\r\n");
        iw.finish();
        CHECK(paper.pages == 1);
        paper.clearInk();
        text(iw, "next page\r\n");
        iw.finish();
        CHECK(paper.pages == 1);
        CHECK(paper.minY < 480);
    }
    {
        Rec paper;
        ImageWriter iw(&paper);
        text(iw, "\x1bH1584");  // 11 in, in 1/144 in units
        for (int i = 0; i < 64; i++) text(iw, "line\r\n");
        iw.finish();
        CHECK(paper.pages == 1);
    }
    if (failures == 0) printf("newpage_test: all passed\n");
    return failures ? 1 : 0;
}
