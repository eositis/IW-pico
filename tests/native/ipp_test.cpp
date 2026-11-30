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
    }

    if (failures) {
        printf("ipp_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("ipp_test: ok\n");
    return 0;
}
