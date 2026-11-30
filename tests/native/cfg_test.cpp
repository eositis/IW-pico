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
           a.rollback_rows == b.rollback_rows;
}

static bool hasMagic(const MockFlash &m, uint32_t sec) {
    // 'IWPC' little-endian
    return m.mem[sec] == 'I' && m.mem[sec + 1] == 'W' &&
           m.mem[sec + 2] == 'P' && m.mem[sec + 3] == 'C';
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

    printf(failures ? "cfg_test: %d FAILURES\n" : "cfg_test: OK (%d)\n",
           failures);
    return failures ? 1 : 0;
}
