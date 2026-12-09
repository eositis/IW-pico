/* Host unit test for the settings console: feeds command lines through
 * iw_console_exec against a RAM NOR-flash mock and asserts config state,
 * persistence, validation failures, and the after_change contract. */
#include "pico/console.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                  \
        }                                                                \
    } while (0)

/* ---------------- NOR mock (erase -> 0xFF, program only clears bits) ---- */
static constexpr uint32_t FLASH_SIZE = 2u * 1024 * 1024;

struct MockFlash {
    std::vector<uint8_t> mem;
    bool failProgram = false;
    MockFlash() : mem(FLASH_SIZE, 0xFF) {}

    static bool erase(void *c, uint32_t off, uint32_t size) {
        auto *m = static_cast<MockFlash *>(c);
        if (off % 4096 || size % 4096 || off + size > m->mem.size())
            return false;
        memset(m->mem.data() + off, 0xFF, size);
        return true;
    }
    static bool program(void *c, uint32_t off, const uint8_t *d, uint32_t n) {
        auto *m = static_cast<MockFlash *>(c);
        if (m->failProgram)
            return false;
        if (off + n > m->mem.size())
            return false;
        for (uint32_t i = 0; i < n; i++)
            if ((m->mem[off + i] & d[i]) != d[i])
                return false;
        for (uint32_t i = 0; i < n; i++)
            m->mem[off + i] &= d[i];
        return true;
    }
    static bool read(void *c, uint32_t off, uint8_t *out, uint32_t n) {
        auto *m = static_cast<MockFlash *>(c);
        if (off + n > m->mem.size())
            return false;
        memcpy(out, m->mem.data() + off, n);
        return true;
    }
    void wire(iw_flash_if *f) {
        f->ctx = this;
        f->erase = erase;
        f->program = program;
        f->read = read;
    }
};

/* ---------------- console harness ---------------------------------------- */
struct Harness {
    MockFlash fl;
    iw_flash_if f;
    iw_cfg cfg;
    iw_console con{};
    std::string out;
    std::vector<bool> fullFlags;
    bool rebooted = false;

    Harness() {
        fl.wire(&f);
        iw_cfg_default(&cfg);
        con.cfg = &cfg;
        con.flash = &f;
        con.puts_msg = [](void *c, const char *m) {
            static_cast<Harness *>(c)->out += m;
            static_cast<Harness *>(c)->out += '\n';
        };
        con.print_ctx = this;
        con.after_change = [](void *c, bool full) {
            static_cast<Harness *>(c)->fullFlags.push_back(full);
        };
        con.change_ctx = this;
        con.status_extra = [](void *c, char *buf, size_t cap) {
            (void)c;
            snprintf(buf, cap, "up 42s  sent 0");
        };
        con.status_ctx = this;
        con.reboot = [](void *c) {
            static_cast<Harness *>(c)->rebooted = true;
        };
        con.reboot_ctx = this;
    }

    bool exec(const char *line) {
        out.clear();
        return iw_console_exec(&con, line);
    }
    bool said(const char *needle) const {
        return out.find(needle) != std::string::npos;
    }
    void clearFlags() { fullFlags.clear(); }
};

int main() {
    Harness h;

    // 1. defaults are reported by status
    h.exec("status");
    CHECK(h.said("dpi 300"));
    CHECK(h.said("ssid (unset)"));
    CHECK(h.said("net dhcp"));
    CHECK(h.said("up 42s"));  // status_extra appended
    CHECK(h.fullFlags.empty());

    // 2. SSID with spaces survives verbatim and is stored
    CHECK(h.exec("ssid My Office Net"));  // true == config committed
    CHECK(h.said("ok"));
    CHECK(!strcmp(h.cfg.ssid, "My Office Net"));
    iw_cfg back;
    CHECK(iw_cfg_load(&h.f, &back));
    CHECK(!strcmp(back.ssid, "My Office Net"));
    CHECK(h.fullFlags.size() == 1 && !h.fullFlags[0]);  // full == false

    // 3. empty SSID query, and SSID clearing
    h.clearFlags();
    h.exec("ssid");
    CHECK(h.said("My Office Net"));
    CHECK(h.fullFlags.empty());
    CHECK(h.exec("ssid clear"));
    CHECK(h.cfg.ssid[0] == '\0');

    // 4. oversize SSID rejected without touching state or flash
    iw_cfg snapshot = h.cfg;
    h.clearFlags();
    CHECK(!h.exec("ssid 123456789012345678901234567890123"));  // 33 chars
    CHECK(h.said("invalid"));
    CHECK(!strcmp(h.cfg.ssid, snapshot.ssid));
    iw_cfg probe;
    bool had = iw_cfg_load(&h.f, &probe);
    CHECK(had && !strcmp(probe.ssid, snapshot.ssid));  // flash untouched
    CHECK(h.fullFlags.empty());

    // 5. passphrase length rules and clear
    CHECK(!h.exec("password short"));
    CHECK(h.said("invalid") && h.cfg.psk[0] == '\0');
    CHECK(h.exec("password secret123"));
    CHECK(!strcmp(h.cfg.psk, "secret123"));
    CHECK(h.exec("password clear"));
    CHECK(h.cfg.psk[0] == '\0');

    // 6. country: case-insensitive, validated
    CHECK(h.exec("country de"));
    CHECK(!strcmp(h.cfg.country, "DE"));
    CHECK(!h.exec("country usa"));
    CHECK(h.said("invalid") && !strcmp(h.cfg.country, "DE"));

    // 7. IPP URI validated by the transport helper (which accepts
    // ipp://, http://, and bare hosts, but not empty hosts or spaces)
    CHECK(!h.exec("ipp ipp://"));
    CHECK(h.said("invalid") && h.cfg.ipp_uri[0] == '\0');
    CHECK(!h.exec("ipp ipp://bad host/"));
    CHECK(h.cfg.ipp_uri[0] == '\0');
    CHECK(h.exec("ipp ipp://192.168.1.50:631/ipp/print"));
    CHECK(!strcmp(h.cfg.ipp_uri, "ipp://192.168.1.50:631/ipp/print"));
    h.exec("ipp");
    CHECK(h.said("ipp://192.168.1.50"));

    // 8. dpi: 72..1440, divisibility no longer required (300 is what the
    // EPSON accepts); good value persists and wants full re-init
    h.clearFlags();
    CHECK(!h.exec("dpi 1441"));
    CHECK(h.said("invalid") && h.cfg.dpi == 300);
    CHECK(h.fullFlags.empty());
    CHECK(h.exec("dpi 360"));
    CHECK(h.cfg.dpi == 360);
    CHECK(h.fullFlags.size() == 1 && h.fullFlags[0]);  // full == true
    CHECK(iw_cfg_load(&h.f, &back) && back.dpi == 360);

    // 9. page / color / autolf. color sets the raster; pwgcolor is gone.
    CHECK(h.exec("page a4"));
    CHECK(h.cfg.page_size == 1);
    CHECK(!h.exec("page tabloid"));
    CHECK(h.said("usage"));
    CHECK(h.cfg.page_size == 1);
    CHECK(h.exec("color color"));
    CHECK(h.cfg.color_mode == 1 && h.cfg.pwg_color == 2);
    CHECK(h.exec("color mono"));
    CHECK(h.cfg.color_mode == 0 && h.cfg.pwg_color == 1);
    CHECK(!h.exec("pwgcolor srgb24"));
    CHECK(h.said("unknown") && h.cfg.color_mode == 0);
    CHECK(h.exec("autolf off"));
    CHECK(h.cfg.auto_lf == 0);

    // 10. idle takes full range, trailing junk rejected, no full re-init
    h.clearFlags();
    CHECK(h.exec("idle 12"));
    CHECK(h.cfg.idle_flush_s == 12);
    CHECK(h.fullFlags.size() == 1 && !h.fullFlags[0]);
    CHECK(!h.exec("idle 99999"));
    CHECK(h.said("invalid") && h.cfg.idle_flush_s == 12);
    CHECK(!h.exec("idle 5x"));
    CHECK(h.said("invalid") && h.cfg.idle_flush_s == 12);

    // 11. rollback: 0 = auto, bounded, full re-init
    CHECK(h.exec("rollback 0"));
    CHECK(h.cfg.rollback_rows == 0);
    CHECK(!h.exec("rollback 5000"));
    CHECK(h.said("invalid") && h.cfg.rollback_rows == 0);

    // 12. static IP parsing incl. rejection of partial arguments
    CHECK(!h.exec("net static 192.168.1.50 192.168.1.1"));
    CHECK(h.said("usage") && h.cfg.ip == 0);
    CHECK(h.exec("net static 192.168.1.50 192.168.1.1 255.255.255.0"));
    CHECK(h.cfg.ip == (192u << 24 | 168u << 16 | 1u << 8 | 50u));
    CHECK(h.cfg.gw == (192u << 24 | 168u << 16 | 1u << 8 | 1u));
    CHECK(h.cfg.netmask == 0xFFFFFF00u);
    CHECK(!h.exec("net static 10.0.0.1 10.0.0.255.1 255.0.0.0"));
    CHECK(h.said("usage") && h.cfg.ip != 0xA000001u);  // gw had 4 octets
    CHECK(h.exec("net dhcp"));
    CHECK(h.cfg.ip == 0 && h.cfg.gw == 0 && h.cfg.netmask == 0);

    // 12b. manual DNS resolver: validated, stored without a radio rejoin,
    //      shown in `net` and `status`; clear returns to the defaults
    //      (DHCP lease resolver, gateway when the address is static).
    h.clearFlags();
    CHECK(!h.exec("net dns 8.8.8"));
    CHECK(h.said("usage") && h.cfg.dns == 0);
    CHECK(!h.exec("net dns 8.8.8.8 extra"));
    CHECK(h.said("usage") && h.cfg.dns == 0);
    CHECK(h.exec("net dns 8.8.8.8"));
    CHECK(h.cfg.dns == 0x08080808u);
    CHECK(h.fullFlags.size() == 1 && !h.fullFlags[0]);  // no full re-init
    CHECK(iw_cfg_load(&h.f, &back) && back.dns == 0x08080808u);
    h.exec("net dns");
    CHECK(h.said("net dns 8.8.8.8"));
    h.exec("status");
    CHECK(h.said("net dhcp dns 8.8.8.8"));
    h.exec("net");
    CHECK(h.said("dns 8.8.8.8"));
    CHECK(h.exec("net dns clear"));
    CHECK(h.cfg.dns == 0);
    h.exec("net");
    CHECK(h.said("dns (dhcp)"));
    CHECK(h.exec("net static 10.1.2.3 10.1.2.1 255.255.255.0"));
    h.exec("net");
    CHECK(h.said("dns (gateway)"));
    h.exec("status");
    CHECK(!h.said("net static 10.1.2.3 dns"));  // no tail when unset
    CHECK(h.exec("net dhcp"));

    // 13. unknown verbs are reported, not remembered
    CHECK(!h.exec("frobnicate loudly"));
    CHECK(h.said("unknown command"));
    CHECK(!h.exec("help"));
    CHECK(h.said("cmds:"));
    CHECK(h.said("ipp find"));
    CHECK(h.said("ipp discover"));

    // ipp find: validated here, probed by the firmware hook.
    CHECK(!h.exec("ipp find"));
    CHECK(h.said("usage: ipp find"));
    CHECK(!h.exec("ipp find nope"));
    CHECK(h.said("usage: ipp find"));
    const char *beforeFind = "ipp://192.168.1.50:631/ipp/print";
    CHECK(!strcmp(h.cfg.ipp_uri, beforeFind));
    CHECK(!h.exec("ipp find 192.168.0.243"));
    CHECK(h.said("not available"));
    CHECK(!strcmp(h.cfg.ipp_uri, beforeFind));
    {
        const char *saved = "ipp://192.168.0.243:631/ipp/print";
        h.con.find = [](void *, const char *ip, char *uri, size_t cap,
                        char *out, size_t outCap) -> bool {
            snprintf(uri, cap, "%s", "ipp://192.168.0.243:631/ipp/print");
            snprintf(out, outCap, "find: EPSON ET-4850\n%s", ip);
            return true;
        };
        h.clearFlags();
        CHECK(h.exec("ipp find 192.168.0.243"));
        CHECK(h.said("find: EPSON ET-4850"));
        CHECK(h.said("ok"));
        CHECK(!strcmp(h.cfg.ipp_uri, saved));
        CHECK(h.fullFlags.size() == 1 && !h.fullFlags[0]);
        h.con.find = [](void *, const char *, char *, size_t, char *out,
                        size_t cap) -> bool {
            snprintf(out, cap, "find: no IPP queue");
            return false;
        };
        CHECK(!h.exec("ipp find 10.0.0.9"));
        CHECK(h.said("no IPP queue"));
        CHECK(!strcmp(h.cfg.ipp_uri, saved));  // failed probe does not save
    }

    // ipp discover: listed here, browsed by the firmware hook.
    CHECK(!h.exec("ipp discover 1 extra"));
    CHECK(h.said("usage: ipp discover"));
    CHECK(!h.exec("ipp discover 0"));
    CHECK(h.said("usage: ipp discover"));
    CHECK(!h.exec("ipp discover"));
    CHECK(h.said("not available"));
    CHECK(!strcmp(h.cfg.ipp_uri, "ipp://192.168.0.243:631/ipp/print"));
    {
        h.con.discover = [](void *, const char *which, char *uri, size_t cap,
                            char *out, size_t outCap) -> bool {
            if (!which[0]) {
                snprintf(out, outCap,
                         "discover: 1\n1 EPSON ET-4850\n  ipp://192.168.0.243:631/ipp/print");
                return false;
            }
            snprintf(uri, cap, "%s", "ipp://192.168.0.243:631/ipp/print");
            snprintf(out, outCap, "discover: EPSON ET-4850");
            return which[0] == '1';
        };
        h.clearFlags();
        CHECK(!h.exec("ipp discover"));
        CHECK(h.said("discover: 1"));
        CHECK(!strcmp(h.cfg.ipp_uri, "ipp://192.168.0.243:631/ipp/print"));
        CHECK(h.exec("ipp discover 1"));
        CHECK(h.said("discover: EPSON ET-4850"));
        CHECK(h.said("ok"));
        CHECK(!strcmp(h.cfg.ipp_uri, "ipp://192.168.0.243:631/ipp/print"));
        CHECK(h.fullFlags.size() == 1 && !h.fullFlags[0]);
    }

    // 14. store failure rolls the config back to the previous value
    iw_cfg before = h.cfg;
    h.fl.failProgram = true;
    CHECK(!h.exec("dpi 720"));
    CHECK(h.said("save failed"));
    CHECK(h.cfg.dpi == before.dpi);
    h.fl.failProgram = false;

    // 15. factory: defaults in RAM, nothing valid left in flash, full re-init
    h.clearFlags();
    CHECK(h.exec("factory"));
    iw_cfg dflt;
    iw_cfg_default(&dflt);
    CHECK(h.cfg.dpi == dflt.dpi && h.cfg.ssid[0] == '\0' &&
          h.cfg.page_size == dflt.page_size);
    iw_cfg gone;
    CHECK(!iw_cfg_load(&h.f, &gone));
    CHECK(h.fullFlags.size() == 1 && h.fullFlags[0]);

    // 16. reboot asks the reboot hook and does not report a config change
    CHECK(!h.exec("reboot"));
    CHECK(h.rebooted);
    CHECK(!h.exec("status"));

    // 17. report email is stored; send uses it and never needs a URL
    CHECK(!h.exec("report email"));
    CHECK(h.said("(unset)"));
    CHECK(!h.exec("report email not-an-email"));
    CHECK(h.said("invalid"));
    CHECK(h.cfg.report_email[0] == '\0');
    CHECK(h.exec("report email owner@example.com"));
    CHECK(!strcmp(h.cfg.report_email, "owner@example.com"));
    {
        iw_cfg back;
        CHECK(iw_cfg_load(&h.f, &back));
        CHECK(!strcmp(back.report_email, "owner@example.com"));
    }
    CHECK(!h.exec("report send"));
    CHECK(h.said("not available"));
    h.con.report_send = [](void *, char *buf, size_t cap) -> bool {
        snprintf(buf, cap, "sent");
        return true;
    };
    CHECK(!h.exec("report send"));
    CHECK(h.said("sent"));
    CHECK(h.exec("report send other@example.com"));
    CHECK(!strcmp(h.cfg.report_email, "other@example.com"));
    CHECK(h.said("ok"));
    CHECK(h.said("sent"));
    h.cfg.report_email[0] = '\0';
    CHECK(!h.exec("report send"));
    CHECK(h.said("set an email first"));
    CHECK(h.exec("report email owner@example.com"));
    CHECK(h.exec("factory"));
    CHECK(h.cfg.report_email[0] == '\0');

    // 18. whitespace-tolerant parsing
    CHECK(h.exec("   page    a4   "));
    CHECK(h.cfg.page_size == 1);
    CHECK(h.exec("ssid Leading and trailing  "));
    CHECK(!strcmp(h.cfg.ssid, "Leading and trailing"));

    printf(failures ? "console_test: %d FAILURES\n" : "console_test: OK (%d)\n",
           failures);
    return failures ? 1 : 0;
}
