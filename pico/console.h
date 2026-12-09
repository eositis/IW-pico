/* USB console command parser for iw-pico.
 *
 * Deliberately plain C with no pico includes: the parser is exercised by a
 * host unit test against the RAM mock flash, and only main.cpp binds it to
 * stdio-USB and the device hooks.
 *
 * Grammar (one command per line, first word = verb):
 *   help
 *   status
 *   ssid <name...> | ssid clear          rest-of-line argument
 *   password <secret...> | password clear
 *   country XX
 *   ipp <uri...> | ipp clear | ipp find <ipv4> | ipp discover [n]
 *   net dhcp | net static A B C | net
 *   page letter | page a4
 *   dpi <72..1440>              300 default and recommended
 *   color mono | color color   (mono = gray raster, color = srgb24)
 *   autolf on | off
 *   idle <0..3600 seconds, 0 = never flush>
 *   rollback <0..2048 rows, 0 = auto>
 *   factory
 *   reboot
 *   test | sample            (reserved for M4/M5 hooks)
 *   scan                     list nearby 2.4 GHz networks (wifi hook)
 *   join <n>                 anchor-join scan result n (wifi hook)
 *   trace on | off | dump | ssc  record/show what the Apple II program sends
 *                            (decoded commands, not raw bytes; trace hook)
 *   report email [addr]     show or store the diagnostic-report address
 *   report send [addr]      POST the diagnostic JSON (addr is stored first)
 */
#ifndef IW_CONSOLE_H
#define IW_CONSOLE_H

#include <stdbool.h>
#include <stddef.h>

#include "cfg/cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct iw_console {
    iw_cfg *cfg;
    const iw_flash_if *flash;

    /* One whole human-readable message per call. */
    void (*puts_msg)(void *ctx, const char *msg);
    void *print_ctx;

    /* Called after a command changed cfg and the store accepted the save
     * (or after factory erased the store and *cfg holds defaults).
     * full=true for factory and net-mode class changes that want a
     * re-initialization; false for value-only tweaks. */
    void (*after_change)(void *ctx, bool full);
    void *change_ctx;

    /* Appended to `status` output (runtime stats owned by main). */
    void (*status_extra)(void *ctx, char *out, size_t cap);
    void *status_ctx;

    void (*reboot)(void *ctx);
    void *reboot_ctx;

    /* Network commands (M4). Both may block for a few seconds on DNS/TCP;
     * the Apple II side just sees serial backpressure meanwhile.  NULL
     * (host builds) makes test/sample report "not available". */
    bool (*probe)(void *ctx, char *out, size_t cap);   /* `test`   */
    void *probe_ctx;
    /* `ipp find <ipv4>`. On success write the URI to save (cap 128) and
     * a short report of model / formats into out. NULL on host builds. */
    bool (*find)(void *ctx, const char *ip, char *uri, size_t uriCap,
                 char *out, size_t outCap);
    void *find_ctx;
    /* `ipp discover` with which empty lists printers into out and returns
     * false. `ipp discover <n>` writes choice n's URI. Returns true only
     * when that URI should be saved. NULL on host builds. */
    bool (*discover)(void *ctx, const char *which, char *uri, size_t uriCap,
                     char *out, size_t outCap);
    void *discover_ctx;
    bool (*sample)(void *ctx, char *out, size_t cap);  /* `sample` */
    void *sample_ctx;
    /* `scan`: active 2.4 GHz survey, one report per distinct AP.  May
     * pause the join state machine for a few seconds. */
    bool (*scan)(void *ctx, char *out, size_t cap);
    void *scan_ctx;
    /* `join <n>`: direct 802.11 join at the nth AP from the last `scan`
     * (explicit bssid+channel), skipping the firmware's internal
     * scan-and-select.  Try it when auth/handshake times out against a
     * network the scan sees clearly.  arg is the typed number (may be
     * empty -> usage). */
    bool (*join)(void *ctx, const char *arg, char *out, size_t cap);
    void *join_ctx;
    /* `trace on|off|dump`: arg is the typed word (may be empty).  The hook
     * prints its own multi-line output; NULL (host builds) reports "not
     * available". */
    void (*trace)(void *ctx, const char *arg);
    void *trace_ctx;
    /* `report send`. Writes one short result line into out. NULL (host
     * builds) reports "not available". The email is already in cfg. */
    bool (*report_send)(void *ctx, char *out, size_t cap);
    void *report_ctx;
} iw_console;

/* Runs one line (no trailing newline). Returns true when a configuration
 * change was committed to the store (a setter succeeded), false for
 * queries, errors, and commands like `reboot` that do not change config. */
/* Firmware installs this so a save writes the journal without the SSID
 * and passphrase (those live in a2pico's shared sector). NULL, the host
 * default, stores the struct as-is. The callback must not modify *live. */
void iw_console_set_persist(bool (*fn)(const iw_flash_if *flash,
                                       const iw_cfg *live));

bool iw_console_exec(iw_console *c, const char *line);

/* Builds the same multi-line report `status` prints: one string, LF
 * between the lines, no trailing newline, truncating at cap.  Returns the
 * length written (excluding NUL).  Shared by the USB console and the
 * Apple II ESC ~ S status page (see pico/main.cpp). */
size_t iw_console_status_text(iw_console *c, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* IW_CONSOLE_H */
