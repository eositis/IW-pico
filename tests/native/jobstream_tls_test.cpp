/* Host test for the TLS plumbing around JobStream, with an in-memory fake
 * transport (no sockets, no mbedTLS -- the real handshake only exists in
 * firmware; tests/tls_probe covers cipher/config compatibility separately).
 *
 * Checks:
 *   - URI scheme handling: ipps:// / https:// select TLS, ipp:// does not,
 *     and iw_uri_split accepts all of them with port 631 by default.
 *   - The transport's `tls` flag is set before connect().
 *   - setTls() rewrites the printer-uri attribute to the matching scheme
 *     (ipps://host:port/path), the URI a printer expects on a TLS link.
 *   - A kept-alive connection the printer closed while idle is replaced
 *     before the next page's first byte instead of losing that page. */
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
    int connects = 0;
    int failConnects = 0;         // next N connect() calls fail
    int lastTls = -1;
    bool open = false;
    bool peerClosed = false;      // printer FIN'd the idle connection
    std::string wire;             // bytes written on the current connection
    std::string allWire;          // bytes written over all connections
    size_t respSent = 0;
    std::string resp;
    int processingLeft = 0;       // queries that should answer "processing"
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

// HTTP 200 + IPP successful-ok (version 1.1, status 0, reqid 1, end tag).
const char kBody[9] = {1, 1, 0, 0, 0, 0, 0, 1, 3};

Fake *F(iw_transport *t) { return static_cast<Fake *>(t->ctx); }

iw_err f_connect(iw_transport *t, const char *, uint16_t) {
    Fake *f = F(t);
    f->connects++;
    if (f->failConnects > 0) {
        f->failConnects--;
        return IW_ECONN;
    }
    f->lastTls = t->tls;
    f->open = true;
    f->peerClosed = false;
    f->wire.clear();
    f->respSent = 0;
    f->stateSent = 0;
    f->stateBuiltAt = static_cast<size_t>(-1);
    return IW_OK;
}
size_t f_space(iw_transport *) { return 4096; }
iw_err f_write(iw_transport *t, const uint8_t *d, size_t n) {
    Fake *f = F(t);
    if (!f->open || f->peerClosed)
        return IW_ECONN;
    f->wire.append(reinterpret_cast<const char *>(d), n);
    f->allWire.append(reinterpret_cast<const char *>(d), n);
    return IW_OK;
}
int pwgCount(const Fake *f) {
    int n = 0;
    size_t p = 0;
    while ((p = f->allWire.find("image/pwg-raster", p)) != std::string::npos) {
        n++;
        p++;
    }
    return n;
}

int f_read(iw_transport *t, uint8_t *buf, size_t cap) {
    Fake *f = F(t);
    if (!f->open)
        return IW_ECONN;
    if (f->peerClosed)
        return 0;
    // Get-Printer-Attributes: answer printer-state, and do it before the
    // print-job path below, which waits for the PWG terminating chunk.
    bool query = f->wire.find("printer-state") != std::string::npos &&
                 f->wire.find("image/pwg-raster") == std::string::npos;
    if (query) {
        if (f->stateBuiltAt != f->wire.size()) {
            int st = f->processingLeft > 0 ? 4 : 3;
            if (f->processingLeft > 0)
                f->processingLeft--;
            f->stateResp = stateReply(st);
            f->stateSent = 0;
            f->stateBuiltAt = f->wire.size();
        }
        if (f->stateSent >= f->stateResp.size())
            return IW_EAGAIN;
        size_t n = f->stateResp.size() - f->stateSent;
        if (n > cap)
            n = cap;
        memcpy(buf, f->stateResp.data() + f->stateSent, n);
        f->stateSent += n;
        return static_cast<int>(n);
    }
    // The reply exists only once the request's terminating chunk is in.
    if (f->wire.size() < 5 ||
        f->wire.compare(f->wire.size() - 5, 5, "0\r\n\r\n") != 0)
        return IW_EAGAIN;
    if (f->respSent >= f->resp.size())
        return IW_EAGAIN;
    size_t n = f->resp.size() - f->respSent;
    if (n > cap)
        n = cap;
    memcpy(buf, f->resp.data() + f->respSent, n);
    f->respSent += n;
    return static_cast<int>(n);
}
void f_close(iw_transport *t) { F(t)->open = false; }

void fakeInit(Fake *f) {
    memset(&f->t, 0, sizeof f->t);
    f->t.ctx = f;
    f->t.connect = f_connect;
    f->t.buf_space = f_space;
    f->t.write = f_write;
    f->t.read = f_read;
    f->t.close = f_close;
    f->resp = "HTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\n"
              "Content-Length: 9\r\n\r\n";
    f->resp.append(kBody, sizeof kBody);
}

// Run one tiny page through `js`; returns the JobStream result.
JobStream::Result onePage(JobStream &js, BandPaper &band,
                          const pwg::PageGeom &geom, ImageWriter &iw) {
    const char *txt = "tls test page\r\n";
    iw.write(reinterpret_cast<const uint8_t *>(txt), strlen(txt));
    iw.finish();
    band.finish();
    for (long guard = 0; guard < 2000000; guard++) {
        JobStream::Result r = js.page(&band, geom);
        if (r == JobStream::R_DONE || r == JobStream::R_DROP)
            return r;
    }
    return JobStream::R_AGAIN;
}

}  // namespace

int main() {
    // ---- URI handling ----
    char host[64], path[96];
    uint16_t port = 0;
    CHECK(iw_uri_split("ipps://192.168.0.243/ipp/print", host, sizeof host,
                       &port, path, sizeof path) == IW_OK);
    CHECK(!strcmp(host, "192.168.0.243") && port == 631 &&
          !strcmp(path, "/ipp/print"));
    CHECK(iw_uri_split("ipps://printer.lan:8631/x", host, sizeof host, &port,
                       path, sizeof path) == IW_OK);
    CHECK(!strcmp(host, "printer.lan") && port == 8631 && !strcmp(path, "/x"));
    CHECK(iw_uri_split("https://p.lan/ipp", host, sizeof host, &port, path,
                       sizeof path) == IW_OK);
    CHECK(iw_uri_is_tls("ipps://a/b"));
    CHECK(iw_uri_is_tls("https://a/b"));
    CHECK(!iw_uri_is_tls("ipp://a/b"));
    CHECK(!iw_uri_is_tls("http://a/b"));
    CHECK(!iw_uri_is_tls("a.lan"));
    CHECK(!iw_uri_is_tls(nullptr));

    // ---- JobStream over the fake ----
    BandPaper::Params p;
    p.dpi = 72;
    p.size = BandPaper::PAGE_LETTER;
    p.color = false;
    p.ringSlots = 768;
    p.rollback = 352;
    std::vector<uint8_t> arena(BandPaper::arenaBytes(p));
    BandPaper band;
    if (!band.init(p, arena.data(), arena.size())) {
        printf("FAIL band init\n");
        return 1;
    }
    static uint8_t ring[40 * 1024];
    static uint8_t scratch[16 * 1024];
    pwg::PageGeom geom;
    geom.dpi = p.dpi;
    geom.widthPx = band.widthPx();
    geom.heightPx = band.heightPx();
    geom.widthPt = 612;
    geom.heightPt = 792;
    geom.color = false;
    geom.mediaName = "na_letter_8.5x11in";
    ImageWriter iw(&band);

    Fake f;
    fakeInit(&f);
    JobStream js;

    // plain ipp://: tls flag clear, printer-uri as configured
    CHECK(js.begin(&f.t, "ipp://192.168.0.243/ipp/print", ring, sizeof ring,
                   scratch, sizeof scratch));
    CHECK(!js.tls());
    CHECK(onePage(js, band, geom, iw) == JobStream::R_DONE);
    CHECK(f.connects == 1 && f.lastTls == 0);
    CHECK(f.allWire.find("ipp://192.168.0.243/ipp/print") != std::string::npos);
    CHECK(f.allWire.find("ipps://") == std::string::npos);

    // Stale keep-alive: printer closed the idle connection.  The next page
    // must reconnect up front and still be delivered.
    f.peerClosed = true;
    CHECK(onePage(js, band, geom, iw) == JobStream::R_DONE);
    CHECK(f.connects == 2);
    CHECK(js.pagesSent() == 2 && js.pagesFailed() == 0);

    // Flip to TLS: reconnects with tls set and an ipps:// printer-uri.
    f.allWire.clear();
    js.setTls(true);
    CHECK(js.tls());
    CHECK(!js.connected());  // setTls drops the old plain connection
    CHECK(onePage(js, band, geom, iw) == JobStream::R_DONE);
    CHECK(f.lastTls == 1);
    CHECK(f.allWire.find("ipps://192.168.0.243:631/ipp/print") !=
          std::string::npos);

    // And back.
    f.allWire.clear();
    js.setTls(false);
    CHECK(onePage(js, band, geom, iw) == JobStream::R_DONE);
    CHECK(f.lastTls == 0);
    CHECK(f.allWire.find("ipp://192.168.0.243:631/ipp/print") !=
          std::string::npos);

    // begin() with an explicit ipps:// URI starts in TLS mode.
    JobStream js2;
    CHECK(js2.begin(&f.t, "ipps://192.168.0.243/ipp/print", ring, sizeof ring,
                    scratch, sizeof scratch));
    CHECK(js2.tls());
    f.allWire.clear();
    CHECK(onePage(js2, band, geom, iw) == JobStream::R_DONE);
    CHECK(f.lastTls == 1);
    CHECK(f.allWire.find("ipps://192.168.0.243/ipp/print") !=
          std::string::npos);

    // A connect that fails before any row is sent must be retried, not
    // counted as a dropped page.
    {
        JobStream jsFail;
        CHECK(jsFail.begin(&f.t, "ipp://192.168.0.243/ipp/print", ring,
                           sizeof ring, scratch, sizeof scratch));
        int baseConn = f.connects;
        f.failConnects = 2;
        CHECK(onePage(jsFail, band, geom, iw) == JobStream::R_DONE);
        CHECK(jsFail.pagesSent() == 1);
        CHECK(jsFail.pagesFailed() == 0);
        CHECK(f.connects == baseConn + 3);  // two failures, then the page
    }

    // Firmware clock: the printer reports "processing" once after page 1.
    // Page 2's raster must not be offered until a later poll says idle,
    // and each page carries its own job-name.
    {
        JobStream js3;
        CHECK(js3.begin(&f.t, "ipp://192.168.0.243/ipp/print", ring, sizeof ring,
                        scratch, sizeof scratch));
        f.allWire.clear();
        f.wire.clear();
        f.processingLeft = 1;
        f.failConnects = 0;
        int64_t clock = 10000000;
        auto pump = [&](JobStream &js) -> JobStream::Result {
            for (long guard = 0; guard < 2000000; guard++) {
                JobStream::Result r = js.page(&band, geom, nullptr, clock);
                if (r == JobStream::R_DONE || r == JobStream::R_DROP)
                    return r;
                if (f.wire.find("printer-state") != std::string::npos &&
                    f.wire.find("image/pwg-raster") == std::string::npos)
                    clock += 1000000;
            }
            return JobStream::R_AGAIN;
        };
        const char *txt = "page line\r\n";
        iw.write(reinterpret_cast<const uint8_t *>(txt), strlen(txt));
        iw.finish();
        band.finish();
        CHECK(pump(js3) == JobStream::R_DONE);
        CHECK(pwgCount(&f) == 1);
        CHECK(f.allWire.find("iw-1") != std::string::npos);
        int connectsAfterFirst = f.connects;

        iw.write(reinterpret_cast<const uint8_t *>(txt), strlen(txt));
        iw.finish();
        band.finish();
        bool heldWhileBusy = false;
        JobStream::Result r2 = JobStream::R_AGAIN;
        for (long guard = 0; guard < 2000000 && r2 == JobStream::R_AGAIN;
             guard++) {
            r2 = js3.page(&band, geom, nullptr, clock);
            if (f.processingLeft == 0 && pwgCount(&f) == 1 &&
                f.wire.find("printer-state") != std::string::npos &&
                f.wire.find("image/pwg-raster") == std::string::npos)
                heldWhileBusy = true;
            if (f.wire.find("printer-state") != std::string::npos &&
                f.wire.find("image/pwg-raster") == std::string::npos)
                clock += 1000000;
        }
        CHECK(heldWhileBusy);
        CHECK(r2 == JobStream::R_DONE);
        CHECK(pwgCount(&f) == 2);
        CHECK(f.connects > connectsAfterFirst);
        CHECK(f.allWire.find("iw-2") != std::string::npos);
        CHECK(js3.pagesSent() == 2 && js3.pagesFailed() == 0);
    }

    if (failures == 0)
        printf("jobstream_tls_test: all passed\n");
    return failures ? 1 : 0;
}
