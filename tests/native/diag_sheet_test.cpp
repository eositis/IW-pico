/* The diagnostic print: a text sheet pushed through ImageWriter, BandPaper
 * and JobStream the way pico/main.cpp print_text_sheet does it -- paint a
 * line, and when the band ring is backpressured run the streamer until it
 * has taken rows. Uses the firmware's real color 300 dpi ring (128 slots,
 * rollback 63) and a fake printer that answers printer-state and the job.
 * The page must reach the wire, with ink, and exactly once. */
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "iwcore/bandpaper.hpp"
#include "iwcore/imagewriter.hpp"
#include "net/jobstream.h"
#include "net/transport.h"

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                  \
        }                                                                \
    } while (0)

namespace {

struct Fake {
    iw_transport t;
    bool open = false;
    int connects = 0;
    std::string wire;
    std::string allWire;
    size_t respSent = 0;
    std::string resp;
    std::string stateResp;
    size_t stateSent = 0;
    size_t stateBuiltAt = static_cast<size_t>(-1);
};

std::string stateReply(int state) {
    std::string body;
    auto u8 = [&](unsigned v) { body.push_back(static_cast<char>(v)); };
    auto u16 = [&](unsigned v) { u8(v >> 8); u8(v); };
    auto u32 = [&](unsigned v) { u16(v >> 16); u16(v); };
    auto attr = [&](unsigned tag, const char *name, const char *val) {
        u8(tag);
        u16(static_cast<unsigned>(strlen(name)));
        body.append(name);
        u16(static_cast<unsigned>(strlen(val)));
        body.append(val);
    };
    u16(0x0101);
    u16(0x0000);
    u32(1);
    u8(0x01);
    attr(0x47, "attributes-charset", "utf-8");
    attr(0x48, "attributes-natural-language", "en");
    u8(0x04);
    u8(0x23);
    u16(13);
    body.append("printer-state");
    u16(4);
    u32(static_cast<unsigned>(state));
    u8(0x03);
    std::string msg =
        "HTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\n\r\n";
    msg.append(body);
    return msg;
}

const char kBody[9] = {1, 1, 0, 0, 0, 0, 0, 1, 3};

Fake *F(iw_transport *t) { return static_cast<Fake *>(t->ctx); }

iw_err f_connect(iw_transport *t, const char *, uint16_t) {
    Fake *f = F(t);
    f->connects++;
    f->open = true;
    f->wire.clear();
    f->respSent = 0;
    f->stateSent = 0;
    f->stateBuiltAt = static_cast<size_t>(-1);
    return IW_OK;
}
size_t f_space(iw_transport *) { return 4096; }
iw_err f_write(iw_transport *t, const uint8_t *d, size_t n) {
    Fake *f = F(t);
    if (!f->open)
        return IW_ECONN;
    f->wire.append(reinterpret_cast<const char *>(d), n);
    f->allWire.append(reinterpret_cast<const char *>(d), n);
    return IW_OK;
}
int f_read(iw_transport *t, uint8_t *buf, size_t cap) {
    Fake *f = F(t);
    if (!f->open)
        return IW_ECONN;
    bool query = f->wire.find("printer-state") != std::string::npos &&
                 f->wire.find("image/pwg-raster") == std::string::npos;
    if (query) {
        if (f->stateBuiltAt != f->wire.size()) {
            f->stateResp = stateReply(3);
            f->stateSent = 0;
            f->stateBuiltAt = f->wire.size();
        }
        if (f->stateSent >= f->stateResp.size())
            return IW_EAGAIN;
        size_t n = f->stateResp.size() - f->stateSent;
        if (n > cap) n = cap;
        memcpy(buf, f->stateResp.data() + f->stateSent, n);
        f->stateSent += n;
        return static_cast<int>(n);
    }
    if (f->wire.size() < 5 ||
        f->wire.compare(f->wire.size() - 5, 5, "0\r\n\r\n") != 0)
        return IW_EAGAIN;
    if (f->respSent >= f->resp.size())
        return IW_EAGAIN;
    size_t n = f->resp.size() - f->respSent;
    if (n > cap) n = cap;
    memcpy(buf, f->resp.data() + f->respSent, n);
    f->respSent += n;
    return static_cast<int>(n);
}
void f_close(iw_transport *t) { F(t)->open = false; }

int pwgCount(const Fake &f) {
    int n = 0;
    size_t p = 0;
    while ((p = f.allWire.find("image/pwg-raster", p)) != std::string::npos) {
        n++;
        p++;
    }
    return n;
}

}  // namespace

/* perByte: check the ring before every byte (what the firmware's sheet
 * loop and the Apple II pump do). Otherwise check once per source line,
 * which let a line past column 80 -- the ImageWriter wraps there on its
 * own and prints another row of text from one byte -- overrun the ring
 * and drop pixel rows. */
static int runSheet(bool perByte, bool verbose);

int main() {
    int dropOld = runSheet(false, false);
    printf("per-line check: dropped ink rows %d (expected > 0: the bug)\n",
           dropOld);
    CHECK(dropOld > 0);
    int dropNew = runSheet(true, true);
    CHECK(dropNew == 0);
    if (failures == 0)
        printf("diag_sheet_test: all passed\n");
    return failures ? 1 : 0;
}

static int runSheet(bool perByte, bool verbose) {
    BandPaper::Params p;
    p.dpi = 300;
    p.size = BandPaper::PAGE_LETTER;
    p.color = true;
    p.ringSlots = 128;
    p.rollback = 63;
    std::vector<uint8_t> arena(BandPaper::arenaBytes(p));
    BandPaper band;
    if (!band.init(p, arena.data(), arena.size())) {
        printf("FAIL band init\n");
        return 1;
    }
    ImageWriter iw(&band);
    iw.setAutoLineFeed(true);

    static uint8_t ring[40 * 1024];
    static uint8_t scratch[41 * 1024];
    pwg::PageGeom geom;
    geom.dpi = p.dpi;
    geom.widthPx = band.widthPx();
    geom.heightPx = band.heightPx();
    geom.widthPt = 612;
    geom.heightPt = 792;
    geom.color = true;
    geom.mediaName = "na_letter_8.5x11in";

    Fake f;
    memset(&f.t, 0, sizeof f.t);
    f.t.ctx = &f;
    f.t.connect = f_connect;
    f.t.buf_space = f_space;
    f.t.write = f_write;
    f.t.read = f_read;
    f.t.close = f_close;
    f.resp = "HTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\n"
             "Content-Length: 9\r\n\r\n";
    f.resp.append(kBody, sizeof kBody);

    JobStream js;
    CHECK(js.begin(&f.t, "ipp://192.168.0.243/ipp/print", ring, sizeof ring,
                   scratch, sizeof scratch));

    /* A real job just finished, so the idle wait is armed. */
    int64_t clock = 10000000;

    /* A diagnostic-sized text. Every third line runs past column 80 (the
     * discovery strings do: device-id, media-supported, formats). */
    std::string txt;
    for (int i = 0; i < 45; i++) {
        char b[96];
        snprintf(b, sizeof b, "%02d make-model EPSON ET-4850 Series line", i);
        txt += b;
        if (i % 3 == 0)
            txt += " MFG:EPSON;CMD:ESCPL2,BDC,D4,D4PX,ESCPR7;CLS:PRINTER;";
        txt += "\n";
    }

    const int burst = BandPaper::burstRowsFor(p.dpi);
    long steps = 0;
    auto service = [&]() {
        clock += 1000;
        steps++;
        js.page(&band, geom, nullptr, clock);
    };

    static const uint8_t esc_at[2] = {0x1b, '@'};
    iw.write(esc_at, 2);
    const char *s = txt.c_str();
    long stuck = 0;
    auto room = [&]() -> bool {
        while (band.backpressured(burst)) {
            service();
            if (++stuck > 3000000) {
                printf("FAIL: ring never drained\n");
                return false;
            }
        }
        return true;
    };
    while (*s) {
        const char *nl = strchr(s, '\n');
        size_t len = nl ? (size_t)(nl - s) : strlen(s);
        size_t off = 0;
        do {
            size_t take = len - off > 128 ? 128 : len - off;
            if (perByte) {
                for (size_t i = 0; i < take; i++) {
                    if (!room()) return 1;
                    iw.write(reinterpret_cast<const uint8_t *>(s) + off + i, 1);
                }
                if (!room()) return 1;
                iw.write(reinterpret_cast<const uint8_t *>("\r"), 1);
                if (!room()) return 1;
                iw.write(reinterpret_cast<const uint8_t *>("\n"), 1);
            } else {
                iw.write(reinterpret_cast<const uint8_t *>(s) + off, take);
                iw.write(reinterpret_cast<const uint8_t *>("\r\n"), 2);
                if (!room()) return 1;
            }
            off += take;
        } while (off < len);
        s = nl ? nl + 1 : s + len;
    }
    static const uint8_t ff = 0x0c;
    iw.write(&ff, 1);
    iw.finish();
    band.finish();

    for (long g = 0; g < 3000000 && js.pagesSent() + js.pagesFailed() == 0; g++)
        service();

    if (verbose)
        printf("steps=%ld sent=%d failed=%d pwg=%d dropped_ink=%u dropped_pages=%u\n",
               steps, js.pagesSent(), js.pagesFailed(), pwgCount(f),
               band.droppedInkRows(), band.droppedPages());
    CHECK(js.pagesSent() == 1);
    CHECK(js.pagesFailed() == 0);
    CHECK(pwgCount(f) == 1);
    return (int)band.droppedInkRows();
}
