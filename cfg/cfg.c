#include "cfg/cfg.h"

#include <string.h>

/* ---- record layout ----------------------------------------------------- */

#define MAGIC 0x43505749u /* 'I','W','P','C' little-endian */
#define VER 4  /* v4: report_email[64] appended at offset 255.
                * v3 added the manual DNS resolver. v1 records migrate
                * once on load (240 -> 300 dpi, see iw_cfg_load); v1 and
                * v2 simply lack dns and load it as 0. v3 lacks the email. */
#define VER_MIN 1
#define REC_HDR 12  /* magic, ver:len, seq */
/* CRC trails the payload; the program length is padded to one flash page
 * (256 B) because the bootrom programs in page units. */
#define CRC_OFF (REC_HDR + P_LEN) /* position in a current-version record */
#define REC_BYTES (CRC_OFF + 4)
#define REC_SIZE 512
/* Immediately below a2pico's shared Wi-Fi sector. On the a2pico2 2 MB
 * map that sector is 0x1FE000; these two are 0x1FC000 and 0x1FD000. */
#define SEC_A IW_CFG_SEC_A
#define SEC_B IW_CFG_SEC_B
#define SEC_SIZE IW_CFG_SEC_SIZE

/* payload offsets (explicitly serialized, no struct padding surprises) */
#define P_SSID 0
#define P_PSK 33
#define P_COUNTRY 98
#define P_IP 101
#define P_GW 105
#define P_MASK 109
#define P_URI 113
#define P_PAGE 241
#define P_DPI 242
#define P_COLOR 244
#define P_PWGC 245
#define P_AUTOLF 246
#define P_IDLE 247
#define P_ROLLBACK 249
#define P_DNS 251     /* v3; v1/v2 records end at 251 and load dns as 0 */
#define P_EMAIL 255   /* v4; v1..v3 records end here and load "" */
#define P_LEN_V2 251  /* payload length written by v1/v2 firmware */
#define P_LEN_V3 255  /* payload length written by v3 firmware */
#define P_LEN 319     /* 255 + report_email[64] */

/* ---- little-endian helpers --------------------------------------------- */

static void p16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static uint16_t g16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static void p32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static uint32_t g32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* CRC-32 (reflected 0xEDB88320), same family as the RP2350 CRC hardware;
 * a byte-at-a-time loop is plenty for a few hundred bytes per save. */
static uint32_t crc32(const uint8_t *p, uint32_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & ~(uint32_t)((c & 1u) - 1u));
    }
    return ~c;
}

/* ---- (de)serialization -------------------------------------------------- */

static void putStr(uint8_t *p, const char *s, unsigned cap) {
    memset(p, 0, cap);
    size_t n = strlen(s);
    if (n > cap - 1)
        n = cap - 1;
    memcpy(p, s, n);
}

static void getStr(char *d, const uint8_t *p, unsigned cap) {
    memcpy(d, p, cap);
    d[cap - 1] = '\0';  /* tolerate a non-NUL-terminated field */
}

static void serialize(const iw_cfg *c, uint8_t *pl) {
    memset(pl, 0, P_LEN);
    putStr(pl + P_SSID, c->ssid, 33);
    putStr(pl + P_PSK, c->psk, 65);
    putStr(pl + P_COUNTRY, c->country, 3);
    p32(pl + P_IP, c->ip);
    p32(pl + P_GW, c->gw);
    p32(pl + P_MASK, c->netmask);
    putStr(pl + P_URI, c->ipp_uri, 128);
    pl[P_PAGE] = c->page_size;
    p16(pl + P_DPI, c->dpi);
    pl[P_COLOR] = c->color_mode;
    pl[P_PWGC] = c->pwg_color;
    pl[P_AUTOLF] = c->auto_lf;
    p16(pl + P_IDLE, c->idle_flush_s);
    p16(pl + P_ROLLBACK, c->rollback_rows);
    p32(pl + P_DNS, c->dns);
    putStr(pl + P_EMAIL, c->report_email, 64);
}

static bool deserialize(const uint8_t *pl, uint16_t len, iw_cfg *c) {
    if (len != P_LEN && len != P_LEN_V3 && len != P_LEN_V2)
        return false;
    iw_cfg_default(c);
    getStr(c->ssid, pl + P_SSID, 33);
    getStr(c->psk, pl + P_PSK, 65);
    getStr(c->country, pl + P_COUNTRY, 3);
    c->ip = g32(pl + P_IP);
    c->gw = g32(pl + P_GW);
    c->netmask = g32(pl + P_MASK);
    getStr(c->ipp_uri, pl + P_URI, 128);
    c->page_size = pl[P_PAGE];
    c->dpi = g16(pl + P_DPI);
    c->color_mode = pl[P_COLOR];
    c->pwg_color = pl[P_PWGC];
    c->auto_lf = pl[P_AUTOLF];
    c->idle_flush_s = g16(pl + P_IDLE);
    c->rollback_rows = g16(pl + P_ROLLBACK);
    if (len >= P_LEN_V3)
        c->dns = g32(pl + P_DNS);
    if (len >= P_LEN)
        getStr(c->report_email, pl + P_EMAIL, 64);
    /* sanity: reject nonsense values rather than propagate them */
    if (c->page_size > 1 || c->color_mode > 1 || c->pwg_color > 2)
        return false;
    if (c->dpi != 0 && (c->dpi < 72 || c->dpi > 1440))
        return false;
    return true;
}

void iw_cfg_default(iw_cfg *c) {
    memset(c, 0, sizeof(*c));
    memcpy(c->country, "US", 3);
    c->page_size = 0;      /* Letter */
    c->dpi = 300;  /* the only resolution the EPSON ET-4850 IPP endpoint
                    * accepts for full-letter PWG raster (600 exceeds its
                    * decode memory; 240/1440 are rejected outright) */
    c->color_mode = 1;     /* color: ribbon planes, srgb24 on the wire */
    c->pwg_color = 2;      /* kept in lockstep with color_mode  */
    c->auto_lf = 1;
    c->idle_flush_s = 8;
    c->rollback_rows = 0;  /* auto */
}

bool iw_cfg_eq(const iw_cfg *a, const iw_cfg *b) {
    return !strcmp(a->ssid, b->ssid) && !strcmp(a->psk, b->psk) &&
           !strcmp(a->country, b->country) && a->ip == b->ip &&
           a->gw == b->gw && a->netmask == b->netmask &&
           !strcmp(a->ipp_uri, b->ipp_uri) && a->page_size == b->page_size &&
           a->dpi == b->dpi && a->color_mode == b->color_mode &&
           a->pwg_color == b->pwg_color && a->auto_lf == b->auto_lf &&
           a->idle_flush_s == b->idle_flush_s &&
           a->rollback_rows == b->rollback_rows && a->dns == b->dns &&
           !strcmp(a->report_email, b->report_email);
}

/* ---- sector scan -------------------------------------------------------- */

typedef struct {
    bool valid;
    uint32_t seq;
    uint8_t payload[P_LEN];
    uint16_t len;
    uint16_t ver;
} Rec;

static bool readSector(const iw_flash_if *f, uint32_t base, Rec *out) {
    /* Static: core 0's stack is 2 KB, and a v4 record is 335 bytes. */
    static uint8_t buf[REC_BYTES];
    memset(out, 0, sizeof(*out));
    if (!f->read || !f->read(f->ctx, base, buf, sizeof(buf)))
        return false;
    if (g32(buf + 0) != MAGIC)
        return false;
    uint16_t ver = g16(buf + 4);
    if (ver < VER_MIN || ver > VER)
        return false;
    uint16_t len = g16(buf + 6);
    /* v1/v2 (len 251), v3 (len 255), and v4 (len 319) all load. The CRC
     * sits right behind the payload the record itself declares. */
    if (len != P_LEN && len != P_LEN_V3 && len != P_LEN_V2)
        return false;
    uint16_t cpos = (uint16_t)(REC_HDR + len);
    if (crc32(buf, cpos) != g32(buf + cpos))
        return false;
    out->valid = true;
    out->seq = g32(buf + 8);
    out->len = len;
    out->ver = ver;
    memcpy(out->payload, buf + REC_HDR, len);
    return true;
}

/* Wrap-safe sequence comparison: a - b interpreted signed. */
static bool newer(uint32_t a, uint32_t b) {
    return (int32_t)(a - b) > 0;
}

bool iw_cfg_load(const iw_flash_if *f, iw_cfg *c) {
    iw_cfg_default(c);
    static Rec a, b;  /* off the 2 KB core-0 stack; not reentered */
    bool va = readSector(f, SEC_A, &a);
    bool vb = readSector(f, SEC_B, &b);
    const Rec *best = NULL;
    if (va && vb)
        best = newer(a.seq, b.seq) ? &a : &b;
    else if (va)
        best = &a;
    else if (vb)
        best = &b;
    if (!best)
        return false;
    if (!deserialize(best->payload, best->len, c))
        return false;
    if (best->ver < 2) {
        /* v1 firmware persisted the old 240 dpi default. 300 dpi is the
         * de-facto standard now (and the value real IPP endpoints accept
         * for full-letter PWG pages), so the legacy default reads as
         * "never configured" and becomes 300.  A dpi the user actually
         * set on v1 is not 240 and carries over untouched -- as do SSID,
         * keys and the IPP URI.  v2-era 240 dpi was already a deliberate
         * console choice, so it survives verbatim.  The next save
         * rewrites the record in the current version. */
        if (c->dpi == 240)
            c->dpi = 300;
    }
    return true;
}

bool iw_cfg_save(const iw_flash_if *f, const iw_cfg *c) {
    static Rec a, b;
    static uint8_t rec[REC_SIZE];
    bool va = readSector(f, SEC_A, &a);
    bool vb = readSector(f, SEC_B, &b);
    uint32_t seq = 1;
    if (va && vb)
        seq = (newer(a.seq, b.seq) ? a.seq : b.seq) + 1;
    else if (va)
        seq = a.seq + 1;
    else if (vb)
        seq = b.seq + 1;

    /* Write into the sector that is NOT holding the newest valid record;
     * a fully invalid pair starts at sector A. */
    uint32_t target;
    if (!va && !vb)
        target = SEC_A;
    else if (!va)
        target = SEC_A;
    else if (!vb)
        target = SEC_B;
    else
        target = newer(a.seq, b.seq) ? SEC_B : SEC_A;

    memset(rec, 0, sizeof(rec));
    p32(rec + 0, MAGIC);
    p16(rec + 4, VER);
    p16(rec + 6, P_LEN);
    p32(rec + 8, seq);
    serialize(c, rec + REC_HDR);
    p32(rec + CRC_OFF, crc32(rec, CRC_OFF));

    if (!f->erase(f->ctx, target, SEC_SIZE))
        return false;
    if (!f->program(f->ctx, target, rec, sizeof(rec)))
        return false;

    /* verify: the newest record must now deserialize back to c */
    Rec chk;
    if (!readSector(f, target, &chk) || chk.seq != seq)
        return false;
    iw_cfg back;
    if (!deserialize(chk.payload, chk.len, &back))
        return false;
    return iw_cfg_eq(&back, c);
}

void iw_cfg_factory(const iw_flash_if *f) {
    f->erase(f->ctx, SEC_A, SEC_SIZE);
    f->erase(f->ctx, SEC_B, SEC_SIZE);
}
