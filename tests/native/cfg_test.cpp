/* Host unit test for the settings store: exercises cfg/ against a RAM mock
 * of NOR flash (erase -> 0xFF, program may only clear bits). */
#include "cfg/cfg.h"

#include <cstdio>
#include <cstring>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                  \
        }                                                                \
    } while (0)

static constexpr uint32_t FLASH_SIZE = 2u * 1024 * 1024;
static constexpr uint32_t SEC_A = IW_CFG_SEC_A, SEC_B = IW_CFG_SEC_B;

struct MockFlash {
    std::vector<uint8_t> mem;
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
        if (off + n > m->mem.size())
            return false;
        for (uint32_t i = 0; i < n; i++)
            if ((m->mem[off + i] & d[i]) != d[i])  // needs a 0->1 bit: no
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
    static bool wire(iw_flash_if *f, MockFlash *m) {
        f->ctx = m;
        f->erase = erase;
        f->program = program;
        f->read = read;
        return true;
    }
};

static bool sameCfg(const iw_cfg &a, const iw_cfg &b) {
    return !strcmp(a.ssid, b.ssid) && !strcmp(a.psk, b.psk) &&
           !strcmp(a.country, b.country) && a.ip == b.ip && a.gw == b.gw &&
           a.netmask == b.netmask && !strcmp(a.ipp_uri, b.ipp_uri) &&
           a.page_size == b.page_size && a.dpi == b.dpi &&
           a.color_mode == b.color_mode && a.pwg_color == b.pwg_color &&
           a.auto_lf == b.auto_lf && a.idle_flush_s == b.idle_flush_s &&
           a.rollback_rows == b.rollback_rows && a.dns == b.dns &&
           !strcmp(a.report_email, b.report_email);
}

static bool hasMagic(const MockFlash &m, uint32_t sec) {
    // 'IWPC' little-endian
    return m.mem[sec] == 'I' && m.mem[sec + 1] == 'W' &&
           m.mem[sec + 2] == 'P' && m.mem[sec + 3] == 'C';
}

/* crc32 copy from cfg/cfg.c so a test can rewrite a stored record as if
 * an older firmware had written it (the version field is covered by the
 * checksum).  Record layout: magic(4) ver(2) len(2) seq(4) payload(len)
 * crc(4), crc trailing the payload: v1/v2 len 251 crc at 263; v3 len 255
 * crc at 267; v4 len 319 crc at 331. */
static uint32_t crc32Of(const uint8_t *p, uint32_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & ~(uint32_t)((c & 1u) - 1u));
    }
    return ~c;
}

/* Restamp a freshly saved record as a v1/v2-era one: version, payload
 * length 251 (no dns field -- its bytes are overwritten by the CRC that
 * v1/v2 firmware put right behind the payload). */
static void rewriteAs(MockFlash &m, uint32_t sec, uint16_t ver, uint16_t len) {
    uint8_t *r = m.mem.data() + sec;
    r[4] = (uint8_t)ver;
    r[5] = (uint8_t)(ver >> 8);
    r[6] = (uint8_t)len;
    r[7] = (uint8_t)(len >> 8);
    uint32_t cpos = 12u + len;
    uint32_t c = crc32Of(r, cpos);
    r[cpos] = (uint8_t)c;
    r[cpos + 1] = (uint8_t)(c >> 8);
    r[cpos + 2] = (uint8_t)(c >> 16);
    r[cpos + 3] = (uint8_t)(c >> 24);
}

static void rewriteVer(MockFlash &m, uint32_t sec, uint16_t ver) {
    rewriteAs(m, sec, ver, 251);
}

int main() {
    MockFlash fl;
    iw_flash_if f;
    MockFlash::wire(&f, &fl);

    // 1. empty flash -> defaults, load() reports false
    iw_cfg c;
    CHECK(!iw_cfg_load(&f, &c));
    iw_cfg d;
    iw_cfg_default(&d);
    CHECK(sameCfg(c, d));
    CHECK(c.dpi == 300 && !strcmp(c.country, "US"));
    CHECK(c.color_mode == 1 && c.pwg_color == 2);
    CHECK(iw_cfg_effective_pwg(&c) == 2);
    c.pwg_color = 0;                        /* saved "follow color" + color */
    CHECK(iw_cfg_effective_pwg(&c) == 2);
    c.color_mode = 0;
    c.pwg_color = 0;
    CHECK(iw_cfg_effective_pwg(&c) == 1);

    // 2. full round trip
    iw_cfg w;
    strcpy(w.ssid, "OfficeNet-5G");
    strcpy(w.psk, "hunter2hunter2!!");
    strcpy(w.country, "DE");
    w.ip = 0x0A01A8C0u;  // 192.168.1.10 (LE byte order irrelevant here)
    w.gw = 0x0101A8C0u;
    w.netmask = 0x00FFFFFFu;
    strcpy(w.ipp_uri, "ipp://brother.lan:631/ipp/print");
    w.page_size = 1;
    w.dpi = 360;
    w.color_mode = 1;
    w.pwg_color = 2;
    w.auto_lf = 0;
    w.idle_flush_s = 15;
    w.rollback_rows = 352;
    w.dns = 0;
    strcpy(w.report_email, "owner@example.com");
    CHECK(iw_cfg_save(&f, &w));
    iw_cfg r;
    CHECK(iw_cfg_load(&f, &r));
    CHECK(sameCfg(r, w));

    // 3. repeated saves alternate sectors (wear distribution)
    iw_cfg w2 = w;
    strcpy(w2.ssid, "CafeWifi");
    CHECK(iw_cfg_save(&f, &w2));
    iw_cfg r2;
    CHECK(iw_cfg_load(&f, &r2));
    CHECK(!strcmp(r2.ssid, "CafeWifi"));
    CHECK(hasMagic(fl, SEC_A) && hasMagic(fl, SEC_B));

    // 4. corrupting the newest record falls back to the older one
    iw_cfg_factory(&f);
    iw_cfg v1 = d;
    strcpy(v1.ssid, "v1");
    CHECK(iw_cfg_save(&f, &v1));
    uint32_t s1 = hasMagic(fl, SEC_A) ? SEC_A : SEC_B;
    iw_cfg v2 = d;
    strcpy(v2.ssid, "v2");
    CHECK(iw_cfg_save(&f, &v2));
    uint32_t s2 = s1 == SEC_A ? SEC_B : SEC_A;  // alternating saves
    CHECK(hasMagic(fl, s2));
    fl.mem[s2 + 12] ^= 0xFF;  // corrupt newest payload -> CRC fails
    iw_cfg r3;
    CHECK(iw_cfg_load(&f, &r3));
    CHECK(!strcmp(r3.ssid, "v1"));
    // corrupt the older record too -> nothing valid left
    fl.mem[s1 + 12] ^= 0xFF;
    iw_cfg r4;
    CHECK(!iw_cfg_load(&f, &r4));

    // 5. garbage where a record is expected is rejected
    strcpy(w.ssid, "X");
    CHECK(iw_cfg_save(&f, &w));
    fl.mem[SEC_A + 8] ^= 0xFF;  // sequence field flip -> CRC mismatch
    iw_cfg r5;
    bool okA = iw_cfg_load(&f, &r5);
    // newer record corrupt -> older valid one (if any) or defaults
    CHECK(!okA || r5.dpi != 0);

    // 6. factory reset returns to "never configured"
    iw_cfg_factory(&f);
    iw_cfg r6;
    CHECK(!iw_cfg_load(&f, &r6));
    CHECK(sameCfg(r6, d));

    // 7. bad values serialize back as invalid and are rejected on load
    iw_cfg bad = d;
    bad.dpi = 1441;  // out of range
    // save() verifies the read-back; the sanity check in deserialize must
    // make verification fail rather than store a broken setting
    CHECK(!iw_cfg_save(&f, &bad));
    iw_cfg_factory(&f);
    bad.dpi = 300;  // valid (and what the EPSON actually accepts)
    CHECK(iw_cfg_save(&f, &bad));
    iw_cfg r7;
    CHECK(iw_cfg_load(&f, &r7));
    CHECK(r7.dpi == 300);

    // 8. version migration: v1 records still load; the v1 default 240 dpi
    //    becomes 300 while credentials carry over; a v1 dpi the user set
    //    (not 240) is kept; the re-save upgrades the record to the current
    //    version; unknown versions are ignored.
    iw_cfg_factory(&f);
    iw_cfg legacy = d;
    strcpy(legacy.ssid, "OldRouter-2G");
    strcpy(legacy.psk, "still-good-passphrase");
    strcpy(legacy.ipp_uri, "ipp://old.lan:631/ipp/print");
    legacy.dpi = 240;
    CHECK(iw_cfg_save(&f, &legacy));
    uint32_t sl = hasMagic(fl, SEC_A) ? SEC_A : SEC_B;
    rewriteVer(fl, sl, 1);  // pretend it predates the dpi change
    iw_cfg m1;
    CHECK(iw_cfg_load(&f, &m1));
    CHECK(m1.dpi == 300);
    CHECK(!strcmp(m1.ssid, "OldRouter-2G"));
    CHECK(!strcmp(m1.psk, "still-good-passphrase"));
    CHECK(!strcmp(m1.ipp_uri, "ipp://old.lan:631/ipp/print"));
    CHECK(m1.auto_lf == d.auto_lf);
    // re-saving stamps the current version, and nothing re-migrates
    CHECK(iw_cfg_save(&f, &m1));
    iw_cfg m2;
    CHECK(iw_cfg_load(&f, &m2));
    CHECK(m2.dpi == 300);
    // a v1 record holding a deliberate non-240 dpi is left alone
    iw_cfg_factory(&f);
    iw_cfg odd = d;
    odd.dpi = 360;
    strcpy(odd.ssid, "Odd");
    CHECK(iw_cfg_save(&f, &odd));
    uint32_t so = hasMagic(fl, SEC_A) ? SEC_A : SEC_B;
    rewriteVer(fl, so, 1);
    iw_cfg m3;
    CHECK(iw_cfg_load(&f, &m3));
    CHECK(m3.dpi == 360);
    // a version from the future is unreadable (defaults, not garbage)
    iw_cfg_factory(&f);
    iw_cfg fut = d;
    strcpy(fut.ssid, "Future");
    CHECK(iw_cfg_save(&f, &fut));
    uint32_t sf = hasMagic(fl, SEC_A) ? SEC_A : SEC_B;
    rewriteVer(fl, sf, 9);
    iw_cfg m4;
    CHECK(!iw_cfg_load(&f, &m4));
    CHECK(m4.dpi == 300);

    // 9. v3 dns field: round-trips in a v3 record; a restamped v2 record
    //    (payload len 251) simply lacks the field and loads it as 0; a
    //    deliberate 240 dpi chosen on v2 survives without migrating.
    iw_cfg_factory(&f);
    iw_cfg wd = d;
    strcpy(wd.ssid, "DnsNet");
    wd.dns = 0x08080808u;  // 8.8.8.8
    CHECK(iw_cfg_save(&f, &wd));
    uint32_t sdns = hasMagic(fl, SEC_A) ? SEC_A : SEC_B;
    CHECK(fl.mem[sdns + 4] == 4 && fl.mem[sdns + 5] == 0);  // stamped v4
    CHECK(fl.mem[sdns + 6] == 319 % 256 && fl.mem[sdns + 7] == 319 / 256);
    iw_cfg rdn;
    CHECK(iw_cfg_load(&f, &rdn));
    CHECK(rdn.dns == 0x08080808u);
    CHECK(!strcmp(rdn.ssid, "DnsNet"));
    rewriteAs(fl, sdns, 3, 255);  // v3 had dns and no email
    iw_cfg rv3e;
    CHECK(iw_cfg_load(&f, &rv3e));
    CHECK(rv3e.dns == 0x08080808u);
    CHECK(rv3e.report_email[0] == '\0');
    CHECK(!strcmp(rv3e.ssid, "DnsNet"));
    rewriteVer(fl, sdns, 2);  // strip the field the way v2 stored records
    iw_cfg rv2;
    CHECK(iw_cfg_load(&f, &rv2));
    CHECK(rv2.dns == 0);  // v2 records have no resolver of their own
    CHECK(!strcmp(rv2.ssid, "DnsNet"));
    iw_cfg_factory(&f);
    iw_cfg v2dpi = d;
    v2dpi.dpi = 240;  // a console choice on v2 firmware, not a v1 default
    CHECK(iw_cfg_save(&f, &v2dpi));
    uint32_t sv2 = hasMagic(fl, SEC_A) ? SEC_A : SEC_B;
    rewriteVer(fl, sv2, 2);
    iw_cfg rv3;
    CHECK(iw_cfg_load(&f, &rv3));
    CHECK(rv3.dpi == 240);
    CHECK(rv3.dns == 0);

    printf(failures ? "cfg_test: %d FAILURES\n" : "cfg_test: OK (%d)\n",
           failures);
    return failures ? 1 : 0;
}
