// srgb24 compositing unit test: BandPaper::compositeSrgb24 must map the
// four 1bpp ink planes (Y, M, C, K — a set bit is ink) to the exact
// ImageWriter II ribbon colors, consume exactly widthPx pixels (padding
// bits in the last plane byte ignored), and blank rows must stream as
// blank.  Also pins the mono flatten: with color=false any non-zero
// plane mask lands in the single black plane.

#include <cstdio>
#include <vector>

#include "iwcore/bandpaper.hpp"

namespace {

int g_fail = 0;
void check(bool ok, const char *what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        g_fail++;
    }
}

struct Case {
    unsigned mask;
    uint8_t r, g, b;
};

// Masks mirror the ESC K ribbon table in imagewriter.cpp.
const Case kCases[] = {
    {8u, 0, 0, 0},           // black
    {1u, 255, 255, 0},       // yellow
    {2u, 255, 0, 255},       // magenta
    {4u, 0, 255, 255},       // cyan
    {1u | 2u, 255, 0, 0},    // orange  (Y+M)
    {1u | 4u, 0, 255, 0},    // green   (Y+C)
    {2u | 4u, 0, 0, 255},    // purple  (M+C)
};

}  // namespace

int main() {
    BandPaper::Params p;
    p.dpi = 120;
    p.size = BandPaper::PAGE_LETTER;
    p.color = true;
    p.ringSlots = 16;
    p.rollback = 6;  // 16 >= 2*6+2
    std::vector<uint8_t> arena(BandPaper::arenaBytes(p));
    BandPaper band;
    if (!band.init(p, arena.data(), arena.size())) {
        printf("FAIL: color band init\n");
        return 1;
    }
    const int bpl = band.bytesPerLine(), w = band.widthPx(), rb = w * 3;
    check(band.planes() == 4, "color band keeps 4 planes");

    // One inked row per ribbon color (x = 0..7), then a padding probe:
    // ink the last widthPx pixels so the composite must stop exactly at
    // widthPx even though the plane byte holds 4 padding bits.
    // ink() takes 1440 dpi device units relative to the platen origin
    // (kOriginX=360 -> band pixel 30 at 120 dpi), per Page::fill.
    const int sc = 1440 / p.dpi;
    const int ox = 360 / sc;
    for (unsigned i = 0; i < sizeof kCases / sizeof kCases[0]; i++)
        band.ink(0, static_cast<int>(i) * sc, 8 * sc, sc, kCases[i].mask);
    // Padding probe: a rect that runs 4 px past the right edge; ink must
    // end exactly at widthPx even though plane bytes pad to 8 bits.
    band.ink((w - ox - 4) * sc, 8 * sc, 8 * sc, sc, 8u);
    band.formFeed();

    if (!band.streamStart()) {
        printf("FAIL: streamStart\n");
        return 1;
    }
    std::vector<uint8_t> px(static_cast<size_t>(rb));
    int y = 0, inked = 0;
    while (!band.pageDone()) {
        if (!band.rowReady()) {
            printf("FAIL: row stream starved at %d\n", y);
            return 1;
        }
        BandPaper::Row r;
        if (!band.nextRow(&r)) {
            printf("FAIL: nextRow at %d\n", y);
            return 1;
        }
        if (r.blank) {
            // Blank must be truly blank (consumer fills white).
            band.noteStreamed(1);
            y++;
            continue;
        }
        inked++;
        BandPaper::compositeSrgb24(r.data, bpl, w, px.data());
        if (y < 7) {
            const Case &c = kCases[y];
            bool ok = true;
            for (int x = 0; x < w; x++) {
                bool inky = x >= ox && x < ox + 8;
                uint8_t er = static_cast<uint8_t>(inky ? c.r : 255);
                uint8_t eg = static_cast<uint8_t>(inky ? c.g : 255);
                uint8_t eb = static_cast<uint8_t>(inky ? c.b : 255);
                if (px[x * 3] != er || px[x * 3 + 1] != eg ||
                    px[x * 3 + 2] != eb) {
                    ok = false;
                    break;
                }
            }
            check(ok, "ribbon color row");
        } else if (y == 8) {
            bool ok = true;
            for (int x = 0; x < w; x++) {
                bool inky = x >= w - 4;
                if (px[x * 3] != (inky ? 0 : 255) ||
                    px[x * 3 + 1] != (inky ? 0 : 255) ||
                    px[x * 3 + 2] != (inky ? 0 : 255)) {
                    ok = false;
                    break;
                }
            }
            check(ok, "padding probe stops at widthPx");
        }
        band.noteStreamed(1);
        y++;
    }
    check(inked == 8, "8 inked rows streamed");
    check(y == band.heightPx(), "full page streamed");

    // Mono band: any plane mask collapses into the single black plane.
    p.color = false;
    BandPaper mono;
    if (!mono.init(p, arena.data(), arena.size())) {
        printf("FAIL: mono band init\n");
        return 1;
    }
    mono.ink(0, 0, 8 * sc, sc, 1u);  // yellow-only mask on a mono writer
    mono.formFeed();
    mono.streamStart();
    BandPaper::Row r;
    if (!mono.nextRow(&r) || r.blank || r.data == nullptr) {
        printf("FAIL: mono yellow row not stored\n");
        return 1;
    }
    // 8 px at the platen origin (ox = 30) straddle a byte boundary at
    // 120 dpi. Plane bytes are MSB-first like the raster: px 30..31 are
    // the two least-significant bits of byte 3, px 32..37 the six
    // most-significant bits of byte 4.
    check(r.data[ox / 8] == 0x03 && r.data[ox / 8 + 1] == 0xFC &&
              r.data[ox / 8 - 1] == 0x00 && r.data[ox / 8 + 2] == 0x00,
          "mono flatten: yellow mask -> black bits");

    if (g_fail) {
        printf("color_test: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("color_test: ok\n");
    return 0;
}
