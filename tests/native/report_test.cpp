/* Schema-1 diagnostic JSON: email is kept, the passphrase is absent. */
#include "report/report.h"

#include <cstdio>
#include <cstring>
#include <string>

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                  \
        }                                                                 \
    } while (0)

int main() {
    const char *secret = "super-secret-passphrase";
    iw_report r;
    char buf[8192];
    size_t n;
    memset(&r, 0, sizeof r);
    r.email = "owner@example.com";
    r.build = 41;
    r.git = "abc";
    r.built = "2026-12-09";
    r.uptime_s = 3;
    r.net_state = "up";
    r.ip = "192.168.0.10";
    r.dns = "auto";
    r.ssid = "say \"hi\"";
    r.country = "US";
    r.ipp_uri = "ipps://192.168.0.243:631/ipp/print";
    r.page = "letter";
    r.dpi = 300;
    r.color = "color";
    r.autolf = 1;
    r.idle_s = 8;
    (void)secret;

    n = iw_report_json(&r, buf, sizeof buf);
    CHECK(n > 0);
    CHECK(std::strstr(buf, secret) == nullptr);
    CHECK(std::strstr(buf, "\"psk\"") == nullptr);
    CHECK(std::strstr(buf, "\"email\":\"owner@example.com\"") != nullptr);
    CHECK(std::strstr(buf, "\"ssid\":\"say \\\"hi\\\"\"") != nullptr);
    CHECK(std::strstr(buf, "\"schema\":1") != nullptr);
    CHECK(std::strstr(buf, "\"printer\":null") != nullptr);
    CHECK(std::strstr(buf, "\"trace\"") == nullptr);
    CHECK(std::strstr(buf, "\"autolf\":true") != nullptr);

    iw_ipp_attrs attrs;
    memset(&attrs, 0, sizeof attrs);
    std::snprintf(attrs.model, sizeof attrs.model, "EPSON ET-4850");
    attrs.state = 3;
    attrs.accepting = 1;
    r.printer = &attrs;
    r.trace = "line\nwith \"q\"";
    n = iw_report_json(&r, buf, sizeof buf);
    CHECK(n > 0);
    CHECK(std::strstr(buf, "\"model\":\"EPSON ET-4850\"") != nullptr);
    CHECK(std::strstr(buf, "\"trace\":\"line\\nwith \\\"q\\\"\"") != nullptr);
    CHECK(std::strstr(buf, secret) == nullptr);

    std::string longTrace(4100, 'A');
    r.trace = longTrace.c_str();
    n = iw_report_json(&r, buf, sizeof buf);
    CHECK(n > 0);
    const char *tr = std::strstr(buf, "\"trace\":\"");
    CHECK(tr != nullptr);
    if (tr) {
        tr += strlen("\"trace\":\"");
        size_t k = 0;
        while (tr[k] == 'A')
            k++;
        CHECK(k == IW_REPORT_TRACE_MAX);
    }

    CHECK(iw_report_json(&r, buf, 8) == 0);
    CHECK(buf[0] == '\0');

    printf(failures ? "report_test: %d FAILURES\n" : "report_test: OK (%d)\n",
           failures);
    return failures ? 1 : 0;
}
