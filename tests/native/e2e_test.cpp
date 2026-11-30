// End-to-end host test: Apple II byte stream -> ImageWriter -> BandPaper
// -> JobStream -> POSIX TCP socket -> mock_ipp.py (scripts/e2e_host.sh
// starts the mock and asserts its report). Exit 0 = engine behaved as the
// mode demanded; non-zero = internal failure.
//
// Modes:
//   default              every page must be accepted (pagesSent == pages)
//   --tolerate-failures  printer may die mid-run; >=1 sent, rest failed
//   --expect-all-failures (dead endpoint) 0 sent, all failed, no hang

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <unistd.h>

#include "iwcore/bandpaper.hpp"
#include "iwcore/imagewriter.hpp"
#include "net/jobstream.h"
#include "posix_transport.h"

namespace {

int g_dpi = 720;

// Deterministic multi-page document: text banner + raw byte block (the
// ESC K arm swallows the count as a color select, so the bytes land as
// ordinary printable text — enough dense ink for the mock's counters),
// then form feed.
// In color mode: banner lines printed through each ImageWriter II ribbon
// color (ESC K n: 0 black, 1 yellow, 2 magenta, 3 cyan) so the composite
// must show pure K/Y/M/C srgb24 triples.
std::vector<uint8_t> makeDoc(int pages, bool color) {
    std::vector<uint8_t> v;
    auto add = [&](const std::string &s) {
        v.insert(v.end(), s.begin(), s.end());
    };
    if (color) {
        static const char *kWords[4] = {"BLACK", "YELLOW", "MAGENTA", "CYAN"};
        for (int p = 1; p <= pages; p++) {
            char buf[80];
            for (int c = 0; c < 4; c++) {
                v.push_back(0x1b);
                v.push_back('K');
                v.push_back(static_cast<uint8_t>('0' + c));
                for (int ln = 0; ln < 10; ln++) {
                    snprintf(buf, sizeof(buf), "%s page %d line %d %s\r\n",
                             kWords[c], p, ln, kWords[c]);
                    add(buf);
                }
            }
            v.push_back(0x1b);
            v.push_back('K');
            v.push_back('0');
            v.push_back(0x0c);
        }
        return v;
    }
    for (int p = 1; p <= pages; p++) {
        char buf[64];
        for (int ln = 0; ln < 12; ln++) {
            snprintf(buf, sizeof(buf), "iw-pico e2e page %d line %d\r\n", p, ln);
            add(buf);
        }
        add("\r\n");
        add({0x1b, 'K', 60});  // ESC K 60: 8-pin graphics, 480 px/line
        for (int row = 0; row < 24; row++) {
            for (int b = 0; b < 60; b++)
                v.push_back(static_cast<uint8_t>(((row + b) & 4) ? 0x00 : 0xFF));
            if (row != 23)
                add({0x1b, 'K', 60});
        }
        add("\r\n");
        for (int ln = 0; ln < 6; ln++) {
            snprintf(buf, sizeof(buf), "trailer %d\r\n", ln);
            add(buf);
        }
        v.push_back(0x0c);  // form feed closes the page
    }
    return v;
}

}  // namespace

int main(int argc, char **argv) {
    const char *uri = "ipp://127.0.0.1:8631/";
    const char *printerUri = nullptr;  // wire printer-uri override
    int pages = 3;
    bool tolerate = false, expectAllFail = false, color = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--uri") && i + 1 < argc)
            uri = argv[++i];
        else if (!strcmp(argv[i], "--printer-uri") && i + 1 < argc)
            printerUri = argv[++i];
        else if (!strcmp(argv[i], "--pages") && i + 1 < argc)
            pages = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dpi") && i + 1 < argc)
            g_dpi = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--tolerate-failures"))
            tolerate = true;
        else if (!strcmp(argv[i], "--expect-all-failures"))
            expectAllFail = true;
        else if (!strcmp(argv[i], "--color"))
            color = true;
        else {
            fprintf(stderr, "unknown arg %s\n", argv[i]);
            return 2;
        }
    }

    BandPaper::Params p;
    p.dpi = g_dpi;
    p.size = BandPaper::PAGE_LETTER;
    p.color = color;
    p.ringSlots = 768;  // >= 2*rollback+2 (validParams)
    p.rollback = 352;
    std::vector<uint8_t> arena(BandPaper::arenaBytes(p));
    BandPaper band;
    if (!band.init(p, arena.data(), arena.size())) {
        fprintf(stderr, "e2e: band init failed\n");
        return 1;
    }

    // Sized for the worst-case color row (2*rowBytes ring budget,
    // 4*rowBytes+16 scratch): letter @ 720 dpi srgb24 = 18360 B/row.
    static uint8_t ring[40 * 1024];
    static uint8_t scratch[80 * 1024];
    iw_transport t;
    iw_posix_transport_init(&t);
    JobStream js;
    if (!js.begin(&t, uri, ring, sizeof(ring), scratch, sizeof(scratch))) {
        fprintf(stderr, "e2e: jobstream begin failed (uri %s)\n", uri);
        return 1;
    }
    if (printerUri)
        js.setAttrUri(printerUri);

    pwg::PageGeom geom;
    geom.dpi = p.dpi;
    geom.widthPx = band.widthPx();
    geom.heightPx = band.heightPx();
    geom.widthPt = 612;
    geom.heightPt = 792;
    geom.color = color;
    geom.mediaName = "na_letter_8.5x11in";

    ImageWriter iw(&band);
    std::vector<uint8_t> doc = makeDoc(pages, color);

    // Interleave feeding (like the SSC FIFO trickling bytes) with
    // streaming; one loop, allocation-free, bounded wall time.
    size_t off = 0;
    bool finished = false;
    int accounted = 0, pageNo = 0;
    long guard = 0;
    while (accounted < pages) {
        // core-0 model: the SSC feed stalls while the band ring is nearly
        // full and the streamer has not caught up.  This is also what
        // bounds the queued-page depth on real hardware.
        if (!band.backpressured(BandPaper::burstRowsFor(g_dpi))) {
            if (off < doc.size()) {
                size_t n = doc.size() - off < 600 ? doc.size() - off : 600;
                iw.write(doc.data() + off, n);
                off += n;
            } else if (!finished) {
                iw.finish();
                band.finish();
                finished = true;
            }
        }
        JobStream::Result r = js.page(&band, geom);
        if (r == JobStream::R_DONE || r == JobStream::R_DROP) {
            if (getenv("IW_E2E_VERBOSE"))
                printf("page %d: %s (status %u)\n", ++pageNo,
                       r == JobStream::R_DONE ? "sent" : "dropped",
                       js.lastStatus());
            accounted++;
        } else if (r == JobStream::R_IDLE && finished &&
                   band.pagesQueued() == 0 && !band.streamActive()) {
            fprintf(stderr, "e2e: out of pages at %d/%d (off %zu/%zu)\n",
                    accounted, pages, off, doc.size());
            return 1;
        } else {
            usleep(1000);
        }
        if (++guard > 8000000) {
            fprintf(stderr, "e2e: exceeded iteration budget at %d/%d\n",
                    accounted, pages);
            return 1;
        }
    }
    t.close(&t);

    uint32_t sent = js.pagesSent(), failed = js.pagesFailed();
    printf("e2e: sent=%u failed=%u uri=%s\n", sent, failed, uri);
    if (expectAllFail)
        return (sent == 0 && failed >= static_cast<uint32_t>(pages)) ? 0 : 1;
    if (tolerate)
        return (sent >= 1 && sent + failed == static_cast<uint32_t>(pages))
                   ? 0
                   : 1;
    if (sent != static_cast<uint32_t>(pages) || failed != 0)
        return 1;
    return 0;
}
