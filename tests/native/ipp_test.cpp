/* Host unit test for the IPP request builder: exact RFC 8010 4.2 wire
 * walk.  Regression guard for the double-tagged attribute stream
 * (value-tag byte repeated before the value length) that made real
 * printers reject every job with IPP 0x0408 behind HTTP 200. */
#include "net/http_ipp.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                  \
        }                                                                \
    } while (0)

static void dump_diff(const uint8_t *got, size_t gn,
                      const std::vector<uint8_t> &want) {
    size_t n = std::min(gn, want.size());
    size_t i = 0;
    while (i < n && got[i] == want[i]) i++;
    printf("  first diff at byte %zu: got 0x%02x want 0x%02x\n", i,
           i < gn ? got[i] : 0, i < want.size() ? want[i] : 0);
    size_t lo = i > 16 ? i - 16 : 0;
    printf("  got : ");
    for (size_t k = lo; k < std::min(n, i + 16); k++) printf("%02x ", got[k]);
    printf("\n  want: ");
    for (size_t k = lo; k < std::min(want.size(), i + 16); k++)
        printf("%02x ", want[k]);
    printf("\n");
}

int main() {
    iw_ipp_params p{};
    p.printer_uri = "ipp://192.168.0.243/ipp/print";
    p.requesting_user = "apple2";
    p.job_name = "page-1";
    p.request_id = 7;

    char buf[1024];
    size_t n = iw_ipp_build_request(buf, sizeof buf, "/ipp/print",
                                    "192.168.0.243", 631, &p);
    CHECK(n > 0);

    const char *head =
        "POST /ipp/print HTTP/1.1\r\nHost: 192.168.0.243:631\r\n"
        "Content-Type: application/ipp\r\nTransfer-Encoding: chunked\r\n"
        "Connection: keep-alive\r\nCache-Control: no-cache\r\n\r\n";
    std::vector<uint8_t> want(head, head + strlen(head));
    want.insert(want.end(), {0x01, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x07,
                             0x01});
    auto A = [&](uint8_t vtag, const char *name, const char *val) {
        size_t nl = strlen(name), vl = strlen(val);
        want.push_back(vtag);  // RFC 8010: exactly one tag byte per attr
        want.push_back(static_cast<uint8_t>(nl >> 8));
        want.push_back(static_cast<uint8_t>(nl & 0xff));
        want.insert(want.end(), name, name + nl);
        want.push_back(static_cast<uint8_t>(vl >> 8));
        want.push_back(static_cast<uint8_t>(vl & 0xff));
        want.insert(want.end(), val, val + vl);
    };
    A(0x47, "attributes-charset", "utf-8");
    A(0x48, "attributes-natural-language", "en");  // RFC 8011 4.1.4
    A(0x45, "printer-uri", "ipp://192.168.0.243/ipp/print");
    A(0x42, "requesting-user-name", "apple2");
    A(0x42, "job-name", "page-1");
    A(0x49, "document-format", "image/pwg-raster");
    want.push_back(0x03);

    CHECK(n == want.size());
    if (memcmp(buf, want.data(), std::min(n, want.size())) != 0) {
        printf("FAIL: IPP prefix differs from RFC 8010 wire form\n");
        dump_diff(reinterpret_cast<const uint8_t *>(buf), n, want);
        failures++;
    }

    /* Host header always carries the port: the EPSON matches the IPP
     * endpoint by full authority and rejects a portless Host with
     * 0x0408 even on 631 (negative-control probe against the printer). */
    n = iw_ipp_build_request(buf, sizeof buf, "/ipp/print", "printer.lan",
                             6011, &p);
    CHECK(n > 0 && n < sizeof buf);
    buf[n] = '\0';
    CHECK(strstr(buf, "\r\nHost: printer.lan:6011\r\n") != nullptr);
    n = iw_ipp_build_request(buf, sizeof buf, "/ipp/print", "printer.lan",
                             631, &p);
    CHECK(n > 0 && n < sizeof buf);
    buf[n] = '\0';
    CHECK(strstr(buf, "\r\nHost: printer.lan:631\r\n") != nullptr);

    /* Defaults when user/job names are NULL. */
    p.requesting_user = nullptr;
    p.job_name = nullptr;
    n = iw_ipp_build_request(buf, sizeof buf, "/ipp/print", "10.0.0.2", 631,
                             &p);
    CHECK(n > 0);
    CHECK(memmem(buf, n, "guest", 5) != nullptr);
    CHECK(memmem(buf, n, "iw-pico", 7) != nullptr);

    /* Response parser: the EPSON answers HTTP 200 + an IPP body whose
     * operation-status says otherwise, over Transfer-Encoding: chunked.
     * Regression: the chunk-data state once ran off the end of every
     * chunked body with IW_EPROTO, and the 0x04xx was invisible. */
    {
        auto run = [](const std::vector<uint8_t> &bytes, iw_http_resp *r) {
            iw_http_resp_init(r);
            for (uint8_t b : bytes)
                if (iw_http_resp_byte(r, b) != IW_OK)
                    return false;
            return true;
        };
        auto add = [](std::vector<uint8_t> *v, const char *s) {
            v->insert(v->end(), s, s + strlen(s));
        };

        std::vector<uint8_t> okv;
        add(&okv, "HTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\n"
                  "Transfer-Encoding: chunked\r\n\r\n9\r\n");
        {
            const uint8_t body[9] = {0x01, 0x01, 0x00, 0x00, 0x00,
                                     0x00, 0x00, 0x01, 0x03};
            okv.insert(okv.end(), body, body + sizeof body);
        }
        add(&okv, "\r\n0\r\n\r\n");
        iw_http_resp r{};
        CHECK(run(okv, &r));
        CHECK(r.complete && r.ok);
        CHECK(r.ippStatus == 0x0000);

        std::vector<uint8_t> bad;  // 0x0408 behind a 200, 72-byte body
        add(&bad, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n48\r\n");
        {
            std::vector<uint8_t> body(72, 0x00);
            body[0] = 0x01;
            body[1] = 0x01;
            body[2] = 0x04;
            body[3] = 0x08;
            bad.insert(bad.end(), body.begin(), body.end());
        }
        add(&bad, "\r\n0\r\n\r\n");
        iw_http_resp r2{};
        CHECK(run(bad, &r2));
        CHECK(r2.complete && r2.ok);  // HTTP lies...
        CHECK(r2.ippStatus == 0x0408);  // ...the IPP body does not

        /* Chunk framing stays out of the capture buffer. */
        uint8_t grab[64];
        const uint8_t ippBody[9] = {0x01, 0x01, 0x00, 0x00, 0x00,
                                    0x00, 0x00, 0x01, 0x03};
        iw_http_resp r3{};
        iw_http_resp_init(&r3);
        r3.capture = grab;
        r3.captureMax = sizeof grab;
        bool capOk = true;
        for (uint8_t b : okv)
            if (iw_http_resp_byte(&r3, b) != IW_OK)
                capOk = false;
        CHECK(capOk);
        CHECK(r3.complete && r3.captureLen == 9);
        CHECK(std::memcmp(grab, ippBody, 9) == 0);
    }

    /* ipp find: attribute walk + queue picker, no sockets. */
    {
        struct Bld {
            std::vector<uint8_t> b;
            void u8(unsigned v) { b.push_back(static_cast<uint8_t>(v)); }
            void u16(unsigned v) { u8(v >> 8); u8(v); }
            void u32(unsigned v) { u16(v >> 16); u16(v); }
            void hdr() { u16(0x0101); u16(0); u32(1); }
            void attr(unsigned tag, const char *name, const char *val) {
                u8(tag);
                u16(static_cast<unsigned>(strlen(name)));
                b.insert(b.end(), name, name + strlen(name));
                u16(static_cast<unsigned>(strlen(val)));
                b.insert(b.end(), val, val + strlen(val));
            }
        };
        Bld body;
        body.hdr();
        body.u8(0x01);
        body.attr(0x47, "attributes-charset", "utf-8");
        body.u8(0x04);
        body.attr(0x45, "printer-uri-supported",
                  "ipp://192.168.0.243:631/ipp/printer");
        body.attr(0x45, "", "ipp://192.168.0.243:631/ipp/print");
        body.attr(0x42, "printer-make-and-model", "EPSON ET-4850");
        body.attr(0x49, "document-format-supported", "image/pwg-raster");
        body.attr(0x49, "", "image/jpeg");
        body.attr(0x44, "pwg-raster-document-type-supported", "sgray_8");
        body.attr(0x44, "", "srgb_8");
        body.u8(0x03);

        iw_ipp_attrs a{};
        CHECK(iw_ipp_walk_attrs(body.b.data(), body.b.size(), &a));
        CHECK(a.nuri == 2);
        CHECK(!strcmp(a.uri[0], "ipp://192.168.0.243:631/ipp/printer"));
        CHECK(!strcmp(a.uri[1], "ipp://192.168.0.243:631/ipp/print"));
        CHECK(!strcmp(a.model, "EPSON ET-4850"));
        CHECK(!strcmp(a.formats, "image/pwg-raster, image/jpeg"));
        CHECK(!strcmp(a.pwg, "sgray_8, srgb_8"));

        /* Identity, firmware, loaded media, and protocol subsets. */
        Bld rich;
        rich.hdr();
        rich.u8(0x04);
        rich.attr(0x42, "printer-make-and-model", "EPSON ET-4850 Series");
        rich.attr(0x42, "printer-name", "ET-4850");
        rich.attr(0x41, "printer-info", "kitchen");
        rich.attr(0x41, "printer-device-id",
                  "MFG:EPSON;MDL:ET-4850 Series;CMD:ESCPL2,PCL;");
        rich.attr(0x45, "printer-uuid", "urn:uuid:et-4850");
        rich.attr(0x42, "printer-firmware-name", "Epson");
        {
            uint8_t oct[4] = {1, 2, 3, 4};
            rich.u8(0x30);
            rich.u16(static_cast<unsigned>(strlen("printer-firmware-version")));
            const char *fn = "printer-firmware-version";
            rich.b.insert(rich.b.end(), fn, fn + strlen(fn));
            rich.u16(4);
            rich.b.insert(rich.b.end(), oct, oct + 4);
        }
        rich.attr(0x41, "printer-firmware-string-version", "01.02.03");
        rich.attr(0x44, "media-ready", "na_letter_8.5x11in");
        rich.attr(0x44, "media-default", "na_letter_8.5x11in");
        rich.attr(0x44, "ipp-versions-supported", "1.1");
        rich.attr(0x44, "", "2.0");
        rich.attr(0x44, "ipp-features-supported", "ipp-everywhere");
        rich.attr(0x44, "uri-security-supported", "none");
        rich.attr(0x44, "", "tls");
        rich.attr(0x44, "print-color-mode-supported", "color");
        rich.attr(0x44, "", "monochrome");
        {
            rich.u8(0x23);
            const char *sn = "printer-state";
            rich.u16(static_cast<unsigned>(strlen(sn)));
            rich.b.insert(rich.b.end(), sn, sn + strlen(sn));
            rich.u16(4);
            rich.u32(3);
            rich.u8(0x22);
            const char *an = "printer-is-accepting-jobs";
            rich.u16(static_cast<unsigned>(strlen(an)));
            rich.b.insert(rich.b.end(), an, an + strlen(an));
            rich.u16(1);
            rich.u8(1);
            rich.u8(0x22);
            const char *cn = "color-supported";
            rich.u16(static_cast<unsigned>(strlen(cn)));
            rich.b.insert(rich.b.end(), cn, cn + strlen(cn));
            rich.u16(1);
            rich.u8(1);
            rich.u8(0x21);
            const char *pn = "pages-per-minute";
            rich.u16(static_cast<unsigned>(strlen(pn)));
            rich.b.insert(rich.b.end(), pn, pn + strlen(pn));
            rich.u16(4);
            rich.u32(15);
            rich.u8(0x23);
            const char *on = "operations-supported";
            rich.u16(static_cast<unsigned>(strlen(on)));
            rich.b.insert(rich.b.end(), on, on + strlen(on));
            rich.u16(4);
            rich.u32(0x0002);
            rich.u8(0x23);
            rich.u16(0);
            rich.u16(4);
            rich.u32(0x000B);
            rich.u8(0x32);
            const char *rn = "pwg-raster-document-resolution-supported";
            rich.u16(static_cast<unsigned>(strlen(rn)));
            rich.b.insert(rich.b.end(), rn, rn + strlen(rn));
            rich.u16(9);
            rich.u32(360);
            rich.u32(360);
            rich.u8(3);
        }
        rich.u8(0x03);
        iw_ipp_attrs richA{};
        CHECK(iw_ipp_walk_attrs(rich.b.data(), rich.b.size(), &richA));
        CHECK(!strcmp(richA.model, "EPSON ET-4850 Series"));
        CHECK(!strcmp(richA.device_id,
                      "MFG:EPSON;MDL:ET-4850 Series;CMD:ESCPL2,PCL;"));
        CHECK(!strcmp(richA.fw_name, "Epson"));
        CHECK(!strcmp(richA.fw_version, "01.02.03"));
        CHECK(!strcmp(richA.media_ready, "na_letter_8.5x11in"));
        CHECK(!strcmp(richA.ipp_versions, "1.1, 2.0"));
        CHECK(!strcmp(richA.ipp_features, "ipp-everywhere"));
        CHECK(!strcmp(richA.security, "none, tls"));
        CHECK(!strcmp(richA.color_modes, "color, monochrome"));
        CHECK(richA.state == 3);
        CHECK(richA.accepting == 1);
        CHECK(richA.color == 1);
        CHECK(richA.ppm == 15);
        CHECK(!strcmp(richA.operations, "2, 11"));
        CHECK(!strcmp(richA.pwg_res, "360 x 360 dpi"));
        char shown[1024];
        size_t shownN = iw_ipp_format_discovery(&richA, shown, sizeof shown);
        CHECK(shownN > 0 && shownN < sizeof shown);
        CHECK(strstr(shown, "make-model EPSON ET-4850 Series"));
        CHECK(strstr(shown, "firmware-ver 01.02.03"));
        CHECK(strstr(shown, "media-ready na_letter_8.5x11in"));
        CHECK(strstr(shown, "state idle (3)"));
        CHECK(strstr(shown, "operations 2, 11"));
        CHECK(strstr(shown, "pwg-res 360 x 360 dpi"));

        /* Octet firmware when the printer sent no string version. */
        Bld fw;
        fw.hdr();
        fw.u8(0x04);
        {
            uint8_t oct[4] = {1, 2, 3, 4};
            fw.u8(0x30);
            const char *fn = "printer-firmware-version";
            fw.u16(static_cast<unsigned>(strlen(fn)));
            fw.b.insert(fw.b.end(), fn, fn + strlen(fn));
            fw.u16(4);
            fw.b.insert(fw.b.end(), oct, oct + 4);
        }
        fw.u8(0x03);
        iw_ipp_attrs fwA{};
        CHECK(iw_ipp_walk_attrs(fw.b.data(), fw.b.size(), &fwA));
        CHECK(!strcmp(fwA.fw_version, "1.2.3.4"));

        char chosen[128];
        CHECK(iw_ipp_pick_queue(&a, "ipp://192.168.0.243:631/ipp/printer",
                                chosen, sizeof chosen));
        CHECK(!strcmp(chosen, "ipp://192.168.0.243:631/ipp/print"));

        /* No queue segment: keep the first supported URI, not the fallback. */
        a.nuri = 1;
        CHECK(iw_ipp_pick_queue(&a, "ipp://fallback/ipp/print", chosen,
                                sizeof chosen));
        CHECK(!strcmp(chosen, "ipp://192.168.0.243:631/ipp/printer"));

        /* Attribute absent: the path that returned 2xx. */
        a.nuri = 0;
        CHECK(iw_ipp_pick_queue(&a, "ipp://192.168.0.243:631/ipp", chosen,
                                sizeof chosen));
        CHECK(!strcmp(chosen, "ipp://192.168.0.243:631/ipp"));

        /* Bytes past the capture cap are not a queue, even if they name one. */
        Bld early;
        early.hdr();
        early.u8(0x04);
        early.attr(0x42, "printer-make-and-model", "EPSON ET-4850");
        early.u8(0x41);
        early.u16(6);
        const char marker[] = "marker";
        early.b.insert(early.b.end(), marker, marker + 6);
        early.u16(IW_IPP_CAPTURE_MAX);
        std::vector<uint8_t> longb = early.b;
        longb.resize(longb.size() + IW_IPP_CAPTURE_MAX, 'x');
        longb.push_back(0x45);
        longb.push_back(0);
        longb.push_back(21);
        const char *late = "printer-uri-supported";
        longb.insert(longb.end(), late, late + 21);
        const char *lateUri = "ipp://late/ipp/print";
        longb.push_back(0);
        longb.push_back(static_cast<uint8_t>(strlen(lateUri)));
        longb.insert(longb.end(), lateUri, lateUri + strlen(lateUri));
        longb.push_back(0x03);
        iw_ipp_attrs b2{};
        CHECK(iw_ipp_walk_attrs(longb.data(), longb.size(), &b2));
        CHECK(b2.nuri == 0);
        CHECK(!strcmp(b2.model, "EPSON ET-4850"));
        CHECK(iw_ipp_pick_queue(&b2, "ipp://192.168.0.243:631/ipp/print",
                                chosen, sizeof chosen));
        CHECK(!strcmp(chosen, "ipp://192.168.0.243:631/ipp/print"));

        CHECK(!iw_ipp_walk_attrs(body.b.data(), 4, &a));
    }

    CHECK(iw_ipp_pwg_kind("sgray_8, srgb_8") == 1);
    CHECK(iw_ipp_pwg_kind("sgray_8") == 2);
    CHECK(iw_ipp_pwg_kind("black_1") == 2);
    CHECK(iw_ipp_pwg_kind("") == 0);
    {
        int kinds[] = {1, 2, 1};
        CHECK(iw_ipp_pick_printer(kinds, 3, 1) == 0);
        CHECK(iw_ipp_pick_printer(kinds, 3, 0) == 1);
        int onlyColor[] = {1, 1};
        CHECK(iw_ipp_pick_printer(onlyColor, 2, 0) == -1);
    }
    {
        iw_ipp_attrs tls{};
        char uri[128];
        snprintf(tls.uri[0], sizeof tls.uri[0], "%s",
                 "ipp://192.168.0.243:631/ipp/print");
        snprintf(tls.uri[1], sizeof tls.uri[1], "%s",
                 "ipps://192.168.0.243:631/ipp/print");
        tls.nuri = 2;
        snprintf(uri, sizeof uri, "%s", "ipp://192.168.0.243:631/ipp/print");
        CHECK(iw_ipp_prefer_tls(&tls, uri, sizeof uri) == 1);
        CHECK(!strcmp(uri, "ipps://192.168.0.243:631/ipp/print"));
        snprintf(uri, sizeof uri, "%s", "ipp://192.168.0.9:631/ipp/print");
        iw_ipp_attrs none{};
        CHECK(iw_ipp_prefer_tls(&none, uri, sizeof uri) == 1);
        CHECK(!strcmp(uri, "ipps://192.168.0.9:631/ipp/print"));
    }

    if (failures) {
        printf("ipp_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("ipp_test: ok\n");
    return 0;
}
