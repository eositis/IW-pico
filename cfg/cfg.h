/* IW-pico settings store: two raw flash sectors, newest-valid record wins.
 *
 * Records are written alternating between the two sectors, so every save
 * erases exactly one sector (wear is halved vs. rewrite-in-place and a torn
 * write can never destroy both generations).  A record is:
 *
 *   off 0   u32 magic 'IWPC'
 *   off 4   u16 version
 *   off 6   u16 payload length
 *   off 8   u32 sequence (monotonic, wrap-safe compare)
 *   off 12  payload
 *   off 12+len  u32 CRC-32 of bytes [0, 12+len) -- the CRC trails the
 *               payload, so older records stay readable: v1/v2 len 251
 *               (CRC at 263), v3 len 255 (CRC at 267), v4 len 319
 *               (CRC at 331). The program length is padded to 512 B.
 *
 * Hardware independent: the flash is reached through iw_flash_if so the
 * store is unit-testable on the host against a RAM mock with real NOR-bit
 * semantics. */
#ifndef IW_CFG_H
#define IW_CFG_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Alternate flash sectors for everything except the SSID and passphrase.
 * Those live in a2pico's shared Wi-Fi record. a2pico_flashsize() is that
 * record's offset: the library already subtracts one sector, or two when
 * RP2350-E10 reserves the last sector. These two sit immediately below it.
 * Host tests define IW_CFG_WIFI_OFF so the same expressions stay constant
 * without pulling in a2pico.h (that header needs the Pico SDK). Exposed
 * for tests; the firmware writes nothing else here. */
#define IW_CFG_SEC_SIZE 4096u
#ifndef IW_CFG_WIFI_OFF
uint32_t a2pico_flashsize(void);
#define IW_CFG_WIFI_OFF a2pico_flashsize()
#endif
#define IW_CFG_SEC_B (IW_CFG_WIFI_OFF - IW_CFG_SEC_SIZE)
#define IW_CFG_SEC_A (IW_CFG_WIFI_OFF - (2u * IW_CFG_SEC_SIZE))

/* Flash access port. erase()/program() mirror the RP2350 bootrom
 * flash_range_erase / flash_range_program contracts (offsets absolute in
 * the XIP flash map, program must land on bits that are still 1). */
typedef struct iw_flash_if {
    void *ctx;
    bool (*erase)(void *ctx, uint32_t offset, uint32_t size);
    bool (*program)(void *ctx, uint32_t offset, const uint8_t *data,
                    uint32_t len);
    /* Firmware binds this to the XIP pointer; the host mock to its RAM. */
    bool (*read)(void *ctx, uint32_t offset, uint8_t *out, uint32_t len);
} iw_flash_if;

typedef struct iw_cfg {
    char ssid[33];        /* Wi-Fi SSID, "" = no wireless configured   */
    char psk[65];         /* WPA2 passphrase (8..63 or empty = open)    */
    char country[3];      /* 2-letter ISO code, e.g. "US"               */
    uint32_t ip;          /* static config; ip == 0 means DHCP          */
    uint32_t gw;
    uint32_t netmask;
    uint32_t dns;         /* manual resolver; 0 = DHCP lease (static: gw)*/
    char ipp_uri[128];    /* ipp://host[:port][/path]                   */
    uint8_t page_size;    /* 0 = Letter, 1 = A4                         */
    uint16_t dpi;         /* 72..1440; default 300 (EPSON-proven)     */
    uint8_t color_mode;   /* 0 = mono, 1 = color                        */
    uint8_t pwg_color;    /* 0 = follow color_mode, 1 = sgray8, 2 = srgb24 */
    uint8_t auto_lf;      /* auto line feed after CR (DIP SW1-7)        */
    uint16_t idle_flush_s;/* flush a partial page after N idle seconds  */
    uint16_t rollback_rows; /* 0 = auto                                 */
    char report_email[64];/* diagnostic report address; "" = unset     */
} iw_cfg;

void iw_cfg_default(iw_cfg *c);

/* The raster follows the color mode. Mono is 8-bit gray; color is srgb24.
 * A stored 0 is the old "auto" value and means the same thing, so a
 * config saved before the two commands were tied still prints color
 * after `color color`. */
static inline uint8_t iw_cfg_pwg_for_color(uint8_t color_mode) {
    return color_mode ? 2u : 1u;
}

static inline void iw_cfg_set_color_mode(iw_cfg *c, uint8_t color_mode) {
    c->color_mode = color_mode ? 1u : 0u;
    c->pwg_color = iw_cfg_pwg_for_color(c->color_mode);
}

static inline uint8_t iw_cfg_effective_pwg(const iw_cfg *c) {
    if (c->pwg_color == 1u || c->pwg_color == 2u)
        return c->pwg_color;
    return iw_cfg_pwg_for_color(c->color_mode);
}

/* Field-wise equality (struct padding must never participate). */
bool iw_cfg_eq(const iw_cfg *a, const iw_cfg *b);

/* Load the newest valid record into *c.  Returns false (and leaves the
 * factory defaults in *c) when no valid record exists. */
bool iw_cfg_load(const iw_flash_if *f, iw_cfg *c);

/* Serialize and store c as the newest record.  Returns true when the
 * record read back afterwards matches c. */
bool iw_cfg_save(const iw_flash_if *f, const iw_cfg *c);

/* Erase both sectors: the device returns to factory defaults. */
void iw_cfg_factory(const iw_flash_if *f);

#ifdef __cplusplus
}
#endif
#endif /* IW_CFG_H */
