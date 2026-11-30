// Byte-exact parity harness: the vendored desktop rasteriser (Page, as
// driven by the gs2_job ink()/formFeed() semantics from job.cpp) versus
// BandPaper streaming through a pwg::RowEncoder. A seeded corpus of printer
// byte streams is fed to both; the PWG stream produced from BandPaper is
// decoded here and compared plane-wise (black plane for mono) against the
// golden Page bitmaps.
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../../iwcore/bandpaper.hpp"
#include "../../iwcore/imagewriter.hpp"
#include "../../iwcore/page.hpp"
#include "../../raster/pwg.hpp"

namespace {

int gFailures = 0;

void fail(const std::string &name, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::fprintf(stderr, "FAIL [%s] ", name.c_str());
    std::vfprintf(stderr, fmt, ap);
    std::fprintf(stderr, "\n");
    va_end(ap);
    gFailures++;
}

// ---- Golden: replicates gs2_job from job.cpp (ink adds kOriginX, dirty on
// any painted rect, finish pushes when dirty or nothing was pushed). ----
struct GoldenPaper : Paper {
    Page open;
    std::vector<std::unique_ptr<Page>> pages;
    bool dirty = false;
    bool printed = false;

    void ink(int x, int y, int w, int h, unsigned planes) override {
        open.fill(x + Page::kOriginX, y, w, h, planes);
        if (w > 0 && h > 0 && planes) {
            dirty = true;
            printed = true;
        }
    }
    void formFeed() override {
        pages.push_back(std::make_unique<Page>(std::move(open)));
        open = Page();
        dirty = false;
    }
    void finishRule(ImageWriter &iw) {
        iw.finish();
        if (dirty || pages.empty()) formFeed();
    }
};

// ---- PWG reader for one mono stream: decodes sync, header and PackBits
// rows exactly like CUPS' raster reader (token <0x80: repeat next pixel
// byte+1 times; token 0x00 = single pixel via the writer's 257-256 wrap;
// token >0x80: 257-token literal pixels; row prefix = repeats-1). ----
struct DecodedPage {
    int heightPx = 0;
    std::vector<uint8_t> bits;  // heightPx * bpl
    int bpl = 0;
};

uint32_t be32(const uint8_t *p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | p[3];
}

// Parse a full stream (sync + n pages) into pages of black-plane rows.
bool decodeStream(const std::vector<uint8_t> &stream,
                  std::vector<DecodedPage> *out, std::string *err) {
    size_t pos = 0;
    if (stream.size() < 4 || be32(stream.data()) != 0x52615332u) {
        *err = "missing RaS2 sync";
        return false;
    }
    pos = 4;
    while (pos < stream.size()) {
        if (stream.size() - pos < pwg::kHeaderLen) {
            *err = "truncated header";
            return false;
        }
        const uint8_t *h = stream.data() + pos;
        pos += pwg::kHeaderLen;
        if (std::memcmp(h, "PwgRaster", 9) != 0) {
            *err = "bad MediaClass (stream misaligned?)";
            return false;
        }
        DecodedPage pg;
        uint32_t hPx = be32(h + 376), bplU = be32(h + 392);
        if (hPx == 0 || hPx > 100000 || bplU == 0 || bplU > 65536) {
            *err = "implausible header fields";
            return false;
        }
        pg.heightPx = static_cast<int>(hPx);
        uint32_t bitsPerPixel = be32(h + 388);
        if (bitsPerPixel != 8) {
            *err = "expected sgray_8 stream in this harness";
            return false;
        }
        // The wire is widthPx gray bytes per row (0x00 ink, 0xFF paper);
        // repack to the golden Page's 1bpp plane (bit set = ink) so the
        // comparison below stays byte-exact.
        const int wireBpl = static_cast<int>(bplU);
        pg.bpl = (wireBpl + 7) / 8;
        pg.bits.assign(static_cast<size_t>(pg.heightPx) * pg.bpl, 0x00);
        // Rows: each entry is a repeat prefix then one PackBits row.
        int row = 0;
        while (row < pg.heightPx) {
            if (pos >= stream.size()) {
                *err = "stream ended mid-page";
                return false;
            }
            int repeats = stream[pos++] + 1;
            // Decode one PackBits row into a scratch, then replicate.
            std::vector<uint8_t> line(static_cast<size_t>(wireBpl), 0xFF);
            int px = 0;
            while (px < wireBpl) {
                if (pos >= stream.size()) {
                    *err = "row ended early";
                    return false;
                }
                int tok = stream[pos++];
                if (tok < 0x80) {
                    if (pos >= stream.size()) {
                        *err = "short repeat run";
                        return false;
                    }
                    uint8_t v = stream[pos++];
                    int n = tok + 1;  // token 0 -> single pixel
                    for (int i = 0; i < n && px < wireBpl; i++)
                        line[px++] = v;
                } else if (tok > 0x80) {
                    int n = 257 - tok;
                    if (pos + static_cast<size_t>(n) > stream.size()) {
                        *err = "short literal run";
                        return false;
                    }
                    for (int i = 0; i < n && px < wireBpl; i++)
                        line[px++] = stream[pos++];
                } else {
                    // 0x80 clear-to-EOL: our writer never emits it (paper
                    // is written explicitly as 0xFF per pixel instead).
                    *err = "unexpected clear-to-EOL token";
                    return false;
                }
            }
            std::vector<uint8_t> packed(static_cast<size_t>(pg.bpl), 0x00);
            for (int x = 0; x < wireBpl; x++)
                if (line[x] == 0x00)
                    packed[x >> 3] |= static_cast<uint8_t>(0x80 >> (x & 7));
            for (int r = 0; r < repeats && row < pg.heightPx; r++, row++)
                std::memcpy(pg.bits.data() + static_cast<size_t>(row) * pg.bpl,
                            packed.data(), static_cast<size_t>(pg.bpl));
        }
        out->push_back(std::move(pg));
    }
    return true;
}

// ---- BandPaper side: drive decoder, stream all pages through encoder. ----
struct Sink : pwg::RowEncoder::Sink {
    std::vector<uint8_t> bytes;
    bool write(const uint8_t *d, size_t n) override {
        bytes.insert(bytes.end(), d, d + n);
        return true;
    }
};

// allowDrops: fuzz corpora with adversarial backfeed (random ESC J n with
// n up to 255 = 12 grid rows) can rewind the print head past the ring's
// rollback window; ink landing on rows already streamed to the "printer"
// is legitimately dropped (the paper physically moved on) and the band
// output must only be verified as an ink SUBSET of the golden bitmap.
// Structured real-world cases must still match byte-exactly.
void runCase(const std::string &name, const std::vector<uint8_t> &bytes,
             bool allowDrops = false) {
    const int kDpi = 720;
    BandPaper::Params p;
    p.dpi = kDpi;
    p.size = BandPaper::PAGE_LETTER;
    p.color = false;
    p.rollback = 512;
    p.ringSlots = BandPaper::heightPx(p) + 2 * p.rollback + 64;

    size_t arenaSize = BandPaper::arenaBytes(p);
    std::vector<uint8_t> arena(arenaSize, 0xAA);
    BandPaper band;
    if (!band.init(p, arena.data(), arenaSize)) {
        fail(name, "band init failed");
        return;
    }

    GoldenPaper golden;
    ImageWriter iwG(&golden), iwB(&band);

    // PWG sink and per-page pump. Pages drain incrementally, exactly like
    // the firmware main loop, so the ring never exceeds its capacity.
    Sink sink;
    pwg::RowEncoder enc;
    const int bpl = band.bytesPerLine();  // packed 1bpp storage stride
    const int wireBpl = band.widthPx();   // sgray_8: one byte per pixel
    std::vector<uint8_t> scratch(pwg::RowEncoder::scratchBytes(wireBpl));
    std::vector<uint8_t> blank(static_cast<size_t>(wireBpl), 0xFF);
    std::vector<uint8_t> grayRow(static_cast<size_t>(wireBpl), 0xFF);
    // Same bit->pixel expansion the firmware JobStream applies pre-encode.
    auto expandGrayRow = [&](const uint8_t *packedRow) {
        int x = 0;
        for (int i = 0; i < bpl && x < wireBpl; i++)
            for (int k = 7; k >= 0 && x < wireBpl; k--, x++)
                grayRow[x] = (packedRow[i] >> k) & 1u ? 0x00 : 0xFF;
    };
    uint8_t sync[4];
    pwg::putSync(sync);
    sink.bytes.insert(sink.bytes.end(), sync, sync + 4);
    int bandPages = 0;
    bool encActive = false;
    int rowsOnPage = 0;
    bool stalled = false;

    auto startPage = [&]() {
        pwg::PageGeom geom;
        geom.dpi = kDpi;
        geom.widthPx = band.widthPx();
        geom.heightPx = band.heightPx();
        geom.widthPt = 612;
        geom.heightPt = 792;
        geom.color = false;
        geom.mediaName = "na_letter_8.5x11in";
        uint8_t header[pwg::kHeaderLen];
        pwg::buildPageHeader(header, geom);
        sink.bytes.insert(sink.bytes.end(), header, header + pwg::kHeaderLen);
        enc.begin(&sink, wireBpl, 1, scratch.data());
        encActive = true;
        rowsOnPage = 0;
    };

    auto pump = [&]() {
        stalled = false;
        while (true) {
            if (!band.streamActive()) {
                if (!band.streamStart()) return;
                startPage();
            }
            while (band.rowReady()) {
                BandPaper::Row r;
                if (!band.nextRow(&r)) return;
                const uint8_t *data;
                if (r.blank) {
                    data = blank.data();
                } else {
                    expandGrayRow(r.data);
                    data = grayRow.data();
                }
                if (!enc.row(data)) {
                    fail(name, "encoder write failed");
                    stalled = true;
                    return;
                }
                band.noteStreamed(1);
                rowsOnPage++;
            }
            if (band.pageDone()) {
                enc.flush();
                if (rowsOnPage != band.heightPx()) {
                    fail(name, "page pumped %d rows, expected %d", rowsOnPage,
                         band.heightPx());
                    stalled = true;
                    return;
                }
                band.streamEnd();
                bandPages++;
                continue;
            }
            return;  // frontier stall: more ink needed before the next rows
        }
    };

    // Feed in small chunks, pumping the streamer between chunks.
    const size_t kChunk = 32;
    for (size_t off = 0; off < bytes.size(); off += kChunk) {
        size_t n = bytes.size() - off < kChunk ? bytes.size() - off : kChunk;
        iwG.write(bytes.data() + off, n);
        iwB.write(bytes.data() + off, n);
        pump();
        if (stalled) return;
    }
    golden.finishRule(iwG);
    iwB.finish();
    band.finish();
    pump();
    if (stalled) return;
    if (band.pagesQueued() != 0 || band.streamActive()) {
        fail(name, "streamer left %d pages queued", band.pagesQueued());
        return;
    }

    // Compare golden pages with decoded band pages.
    std::vector<DecodedPage> decoded;
    std::string err;
    if (!decodeStream(sink.bytes, &decoded, &err)) {
        fail(name, "decode: %s", err.c_str());
        return;
    }

    if (golden.pages.size() != decoded.size()) {
        fail(name, "page count golden=%zu band=%zu", golden.pages.size(),
             decoded.size());
        return;
    }
    if (golden.printed != band.didPrint())
        fail(name, "didPrint mismatch golden=%d band=%d", (int)golden.printed,
             (int)band.didPrint());

    // Two-tier comparison:
    //  - No dropped ink -> byte-exact equality with the golden bitmap.
    //  - Dropped ink (backfeed past the rollback window; see bandpaper.hpp)
    //    -> the band stream must still be a SUBSET of the golden ink: never
    //       extra or misplaced bits, only missing overlay ink on rows that
    //       were already streamed when the head rewound onto them.
    const bool strict = band.droppedInkRows() == 0;
    if (!strict && !allowDrops) {
        fail(name, "%u ink rows dropped (ring too small?)",
             band.droppedInkRows());
        return;
    }
    unsigned diffRows = 0;
    for (size_t i = 0; i < golden.pages.size(); i++) {
        const Page &gp = *golden.pages[i];
        const DecodedPage &bp = decoded[i];
        const uint8_t *gbits = gp.bits[3].data();  // black plane
        for (int y = 0; y < bp.heightPx; y++) {
            const uint8_t *g = gbits + static_cast<size_t>(y) * Page::kStride;
            const uint8_t *b = bp.bits.data() + static_cast<size_t>(y) * bp.bpl;
            if (std::memcmp(g, b, Page::kStride) == 0) continue;
            diffRows++;
            if (strict) {
                int x = 0;
                while (x < Page::kStride && g[x] == b[x]) x++;
                fail(name,
                     "page %zu row %d differs at byte %d (golden %02x band %02x)",
                     i, y, x, g[x], b[x]);
                return;
            }
            for (int x = 0; x < Page::kStride; x++)
                if ((b[x] & ~g[x]) != 0) {
                    fail(name,
                         "page %zu row %d byte %d: band has ink golden lacks "
                         "(%02x vs %02x) - misplaced, not a backfeed drop",
                         i, y, x, b[x], g[x]);
                    return;
                }
        }
    }
    if (!strict)
        std::fprintf(stderr,
                     "   (subset-match: %u dropped rows, %u diff rows)\n",
                     band.droppedInkRows(), diffRows);
}

// ---- Corpus ----
std::vector<uint8_t> asc(const char *s) {
    return std::vector<uint8_t>(s, s + std::strlen(s));
}

std::vector<uint8_t> makeTextCase() {
    std::vector<uint8_t> v = asc("Hello, Apple II! This is the iw-pico "
                                 "parity test with a long line that must "
                                 "wrap past the right margin at 132 columns. "
                                 "0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghij"
                                 "klmnopqrstuvwxyz 0123456789 !\"#$%&'()*+,-./\r\n"
                                 "Second line with a tab\there.\r\n");
    v.push_back(0x0c);  // form feed
    v.insert(v.end(), {'L','a','s','t','\r','\n'});
    return v;
}

std::vector<uint8_t> makeCommandsCase() {
    std::vector<uint8_t> v;
    auto add = [&](std::initializer_list<int> bs) {
        for (int b : bs) v.push_back(static_cast<uint8_t>(b));
    };
    add({0x1b, '@'});                      // ESC @ init
    add({0x1b, 'P'});                      // 10 cpi
    add({'t','e','n',' ','c','p','i','\r','\n'});
    add({0x1b, 'X'});                      // 12 cpi
    add({'t','w','e','l','v','e','\r','\n'});
    add({0x1b, 'E'}); add({'B','O','L','D','\r','\n'}); add({0x1b, 'F'});
    add({0x1b, 'D'}); add({'U','N','D','E','R','\r','\n'}); add({0x1b, 'T'});
    add({0x1b, 'P'});                      // subscript script
    add({'s','u','b','\r','\n'});
    add({0x1b, 'A'});                      // superscript
    add({'s','u','p','\r','\n'});
    for (int n : {1, 40, 255}) {           // ESC J forward feeds
        add({0x1b, 'J', n});
    }
    add({0x1b, '!'});                      // reverse line feed
    add({0x1b, '3', 20});                  // ESC 3 n: line spacing? (param)
    add({'r','e','v','e','r','s','e','d','\r','\n'});
    add({0x1b, '0'});                      // restore line spacing / reset cmd
    add({'a','f','t','e','r','\r','\n'});
    // 8-pin graphics: ESC K n L n H? decoder: ESC K n (single byte count)
    add({0x1b, 'K', 20});
    for (int i = 0; i < 20; i++) v.push_back(static_cast<uint8_t>(0xC0 + i * 3));
    add({0x0d, 0x0a});
    // 24-pin graphics D1: ESC * m nL nH then 3n bytes
    add({0x1b, '*', 0, 10, 0});
    for (int i = 0; i < 30; i++) v.push_back(static_cast<uint8_t>(i * 9 + 5));
    add({0x0d, 0x0a});
    // 24-pin double-density D2
    add({0x1b, '*', 1, 10, 0});
    for (int i = 0; i < 60; i++) v.push_back(static_cast<uint8_t>(255 - i));
    add({0x0c});
    add({'a','f','t','e','r',' ','F','F','\r','\n'});
    return v;
}

std::vector<uint8_t> makeFeedStormCase() {
    std::vector<uint8_t> v;
    const char *line = "line before storm\r\n";
    v.insert(v.end(), line, line + std::strlen(line));
    for (int i = 0; i < 40; i++) v.push_back(0x0c);   // blank page spam
    const char *after = "after storm\r\n";
    v.insert(v.end(), after, after + std::strlen(after));
    for (int i = 0; i < 200; i++) v.push_back(0x0a);  // LF spam overflows page
    v.insert(v.end(), line, line + std::strlen(line));
    return v;
}

std::vector<uint8_t> makeFuzzCase(uint32_t seed, double printableRatio) {
    std::mt19937 rng(seed);
    std::vector<uint8_t> v;
    int len = 2000 + static_cast<int>(seed % 3000);
    std::uniform_real_distribution<> pick(0.0, 1.0);
    std::uniform_int_distribution<> byteD(0, 255);
    std::uniform_int_distribution<> asciiD(0x20, 0x7e);
    for (int i = 0; i < len; i++) {
        if (pick(rng) < printableRatio)
            v.push_back(static_cast<uint8_t>(asciiD(rng)));
        else
            v.push_back(static_cast<uint8_t>(byteD(rng)));
    }
    return v;
}

// Strict family corpus: printable chars plus CR/LF/TAB/FF only -- never
// ESC -- so the print head never rewinds and every ink row must reach the
// streamer intact (zero drops, byte-exact match).
std::vector<uint8_t> makeTextFuzzCase(uint32_t seed) {
    std::mt19937 rng(0x7E170000u + seed);
    size_t len = 1500 + rng() % 3000;
    std::vector<uint8_t> v;
    v.reserve(len);
    for (size_t i = 0; i < len; i++) {
        switch (rng() % 64) {
            case 0: v.push_back('\n'); break;
            case 1: v.push_back('\r'); break;
            case 2: v.push_back('\t'); break;
            case 3: v.push_back('\f'); break;
            default: v.push_back(static_cast<uint8_t>(0x20 + rng() % 0x5f));
        }
    }
    return v;
}

}  // namespace

// Optional argv[1]: substring filter so single cases can be debugged fast.
int main(int argc, char **argv) {
    const char *filter = argc > 1 ? argv[1] : nullptr;
    auto run = [&](const std::string &name, const std::vector<uint8_t> &bytes,
                   bool allowDrops = false) {
        bool sel = !filter;
        if (filter)
            sel = filter[0] == '^' ? name == filter + 1
                                   : name.find(filter) != std::string::npos;
        if (sel) {
            std::fprintf(stderr, "== %s\n", name.c_str());
            runCase(name, bytes, allowDrops);
        }
    };
    run("text", makeTextCase());
    run("commands", makeCommandsCase());
    run("feed-storm", makeFeedStormCase());
    run("repeat-char", asc((std::string("A") + '\x14' + "B").c_str()));
    // Strict family: pure text traffic (no escape sequences, hence no
    // backfeed) must always match byte-exactly with zero dropped rows.
    for (uint32_t s = 1; s <= 150; s++)
        run("fuzztext-" + std::to_string(s), makeTextFuzzCase(s), false);
    // Command family: random byte soup; adversarial rewind may legitimately
    // drop overlay ink, so verify the subset invariant instead.
    for (uint32_t s = 1; s <= 300; s++)
        run("fuzz-" + std::to_string(s),
            makeFuzzCase(s, s % 3 == 0 ? 0.95 : 0.6), true);

    if (gFailures == 0) {
        std::printf("parity: all cases match (%d dpi, black plane)\n", 720);
        return 0;
    }
    std::fprintf(stderr, "parity: %d failures\n", gFailures);
    return 1;
}
