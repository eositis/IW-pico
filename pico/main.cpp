/* iw-pico firmware: Apple II Super Serial Card emulation on a2pico whose
 * printer output is rasterized on the fly and streamed as PWG to an IPP
 * printer on the local network.
 *
 * Core 1 runs a2pico's PIO bus emulation plus apple/board.c's `board()`
 * loop (SSC register emulation, 2 KB ROM served from incbin.S).  Core 0
 * (here) decodes the ImageWriter II command stream, paints into a
 * BandPaper row ring, and streams closed pages through JobStream.
 *
 * Console: USB CDC at 57600-equivalent usage; type `help`.
 *
 * Memory map note: the settings store lives at flash offsets 0x1FC000 /
 * 0x1FD000 (see cfg/cfg.h); a2pico keeps its own Wi-Fi credentials at
 * PICO_FLASH_SIZE_BYTES - 2*FLASH_SECTOR_SIZE, which never collides.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <malloc.h>
#include <string.h>
#include <unistd.h>

#include "hardware/adc.h"
#include "hardware/gpio.h"
#include "hardware/watchdog.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "pico/time.h"

/* Generated at build time by scripts/bump_build.cmake (CMake target
 * iw_build_stamp): IW_BUILD_NUM / IW_BUILD_DATE / IW_BUILD_GIT. */
#include "iw_build.h"

extern "C" {
#include "a2pico.h"
#include "apple/board.h"
#include "cfg/cfg.h"
#include "pico/console.h"
#include "pico/flash_store.h"
#include "pico/cyw43_arch.h"
#include "cyw43.h"
#include "cyw43_country.h"
}

#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/apps/mdns.h"
#include "net/mdns_browse.h"

/* Browse results. The search callback runs inside lwIP and only writes
 * this table; it does not connect or allocate. */
static iw_mdns_table g_disc;
static int g_discTls;

extern "C" void iw_mdns_on_answer(struct mdns_answer *ans, const char *varpart,
                                  int varlen, int flags, void *arg) {
    char domain[96];
    (void)flags;
    (void)arg;
    if (iw_mdns_decode_name(ans->info.domain.name, (int)ans->info.domain.length,
                            domain, sizeof domain) < 0)
        return;
    iw_mdns_answer(&g_disc, (int)ans->info.type, domain,
                   (const uint8_t *)varpart, varlen, g_discTls);
}

#include "iwcore/bandpaper.hpp"
#include "iwcore/imagewriter.hpp"
#include "iwcore/tracelog.hpp"
#include "net/http_ipp.h"
#include "net/jobstream.h"
#include "net/lwip_transport.h"
#include "net/transport.h"

namespace {

/* ---------------- static arenas (no heap beyond STL's small uses) ------ */
alignas(8) uint8_t g_bandArena[224 * 1024];
/* Ring needs one worst-case encoded row (2x PackBits expansion + chunk
 * framing).  Scratch is 4 row-buffers + slack (see JobStream::page).
 * Sized for what is actually used -- 300 dpi gray8 needs ~10 KB, 300 dpi
 * srgb24 ~31 KB, 400 dpi srgb24 ~41 KB -- because every byte left over is
 * heap, and the heap (about 77 KB total) is shared by lwIP, mbedTLS and
 * the ImageWriter decoder; running it dry reboots the card mid-print.
 * Finer than 400 dpi srgb24 fails the page cleanly (see JobStream). */
alignas(4) uint8_t g_jsRing[40 * 1024];
alignas(4) uint8_t g_jsScratch[41 * 1024];

/* ---------------- device state ------------------------------------------ */
iw_cfg g_cfg;
BandPaper g_band;
ImageWriter *g_printer = nullptr;           // allocated from tiny heap once
JobStream g_jobs;
pwg::PageGeom g_geom;
uint32_t g_rxBytes = 0;
bool g_rxActive = false;                    // bytes since last flush check
int64_t g_lastRxUs = 0;
TraceLog g_trace;                           // `trace on|off|dump`
/* Longest time the main loop went without servicing a non-empty SIO FIFO
 * (a blocked loop; ring backpressure does not count).  The Apple II sees TDRE low for that long; a host
 * program with a short printer timeout beeps/retries when it is large. */
int64_t g_lastPumpUs = 0;
uint32_t g_maxPumpGapMs = 0;
int64_t g_noPopSinceUs = 0;
uint32_t g_seenLongCnt = 0;
/* Gaps with no byte from the Apple II (FIFO empty, loop running): the
 * program was busy elsewhere -- computing, waiting on the disk or keyboard,
 * ringing the bell (BELL is ~100 ms).  Bins: 40-90, 90-130, 130-300, >300 ms. */
int64_t g_lastByteUs = 0;
uint32_t g_quietBin[4] = {0, 0, 0, 0};
uint32_t g_quietWorstMs = 0;
uint32_t g_maxStallMs = 0;
extern "C" char __StackLimit;
/* Heap headroom: free = freed chunks + untouched space up to the stack.
 * g_minHeapFree is the low-water mark seen (sampled, so a lower brief dip
 * can slip through).  A crash on big prints usually means this hit 0. */
uint32_t g_minHeapFree = 0xFFFFFFFFu;
uint32_t heap_free_now(void) {
    struct mallinfo mi = mallinfo();
    return (uint32_t)mi.fordblks + (uint32_t)(&__StackLimit - (char *)sbrk(0));
}
void sample_heap(void) {
    uint32_t f = heap_free_now();
    if (f < g_minHeapFree)
        g_minHeapFree = f;
}
const char *g_bootReason = "power-on";
constexpr uint32_t kRebootMagic = 0xB007B007u;  // longest TDRE-low stretch (backpressure or blocked)

/* ---------------- network bring-up --------------------------------------
 * cyw43 runs on the threadsafe-background async context: lwIP is serviced
 * from a core-0 Alarm IRQ whenever the main loop is not inside
 * cyw43_arch_lwip_begin()/end().  Core 1 (the Apple II side) never
 * touches lwIP, and the Apple II merely feels serial backpressure during
 * connect stalls, which is exactly what a real offline printer does.  */
enum NetState { NET_OFF, NET_CONNECTING, NET_LINKED, NET_UP };
bool g_cyw43Inited = false;
NetState g_netState = NET_OFF;
absolute_time_t g_netDeadline;    // join / DHCP budget
absolute_time_t g_netRetry;       // when NET_OFF retries
uint32_t g_netBackoffMs = 3000;   // 3 s .. 60 s
bool g_staticApplied = false;
/* Which PSK suite the next join asks for.  A WPA3-only AP ignores a
 * WPA2 open-system auth and the driver then sits at join-state 0x0001
 * ("auth never acked") — the same signature as an AP that never heard
 * the frame.  Rotate after that stall, and keep the suite that worked. */
int g_authTry = 0;

uint32_t cfg_country(void) {
    char a = g_cfg.country[0], b = g_cfg.country[1];
    if (!a || !b) return CYW43_COUNTRY_WORLDWIDE;
    if (a >= 'a' && a <= 'z') a -= 32;
    if (b >= 'a' && b <= 'z') b -= 32;
    return CYW43_COUNTRY(a, b, 0);
}

void net_schedule_retry(void) {
    g_netState = NET_OFF;
    g_netRetry = make_timeout_time_ms(g_netBackoffMs);
    if (g_netBackoffMs < 60000) g_netBackoffMs *= 2;
}

/* Load wl firmware and bring the STA interface up, once.  Without an
 * active STA, cyw43_wifi_join answers -EPERM before it ever looks at
 * the credentials. */
bool net_ensure_radio(void) {
    if (g_cyw43Inited) return true;
    int e = cyw43_arch_init_with_country(cfg_country());
    if (e != 0) {
        printf("!! cyw43 init failed (%d)\r\n", e);
        return false;
    }
    cyw43_arch_enable_sta_mode();
#ifdef CYW43_WL_GPIO_SMPS_PIN
    /* WL_GPIO1 high holds the onboard regulator in PWM mode (lower 3V3
     * ripple at light load) — cheap insurance for radio RX on USB power. */
    cyw43_arch_gpio_put(CYW43_WL_GPIO_SMPS_PIN, true);
#endif
    /* Always-on radio: a wall-powered printer card gains nothing from
     * power save, and it adds latency to the first DHCP/ARP exchanges. */
    cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM);
    g_cyw43Inited = true;
    printf("net: radio up\r\n");
    return true;
}

constexpr int kAuthSuites = 3;

uint32_t sta_auth_type(void) {
    if (!g_cfg.psk[0]) return CYW43_AUTH_OPEN;
    switch (g_authTry % kAuthSuites) {
    case 1: return CYW43_AUTH_WPA3_SAE_AES_PSK;
    case 2: return CYW43_AUTH_WPA2_MIXED_PSK;
    default: return CYW43_AUTH_WPA2_AES_PSK;
    }
}

const char *sta_auth_name(uint32_t auth) {
    if (auth == CYW43_AUTH_OPEN) return "open";
    if (auth == CYW43_AUTH_WPA3_SAE_AES_PSK) return "wpa3-sae";
    if (auth == CYW43_AUTH_WPA2_MIXED_PSK) return "wpa2-mixed";
    return "wpa2";
}

/* Leave only when a previous attempt or link is still live, then wait
 * until DISASSOC has cleared wifi_join_state, so the next join does not
 * race the previous session's teardown event. */
void sta_quiesce(void) {
    int ls = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
    if (ls == CYW43_LINK_DOWN) return;
    cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
    absolute_time_t until = make_timeout_time_ms(400);
    while (!time_reached(until)) {
        cyw43_arch_lwip_begin();
        uint32_t js = cyw43_state.wifi_join_state;
        cyw43_arch_lwip_end();
        if ((js & 0x000fu) == 0) break;
        sleep_ms(10);
        watchdog_update();
    }
}

/* bssid null: firmware scan-and-select.  Otherwise an anchored join at
 * a scanned BSSID and channel.  err receives a short reason on failure. */
bool sta_begin_join(const uint8_t *bssid, uint32_t channel, char *err,
                    size_t errcap) {
    if (!net_ensure_radio()) {
        snprintf(err, errcap, "cyw43 unavailable");
        return false;
    }
    sta_quiesce();
    uint32_t auth = sta_auth_type();
    const char *key = g_cfg.psk[0] ? g_cfg.psk : nullptr;
    int e;
    if (bssid) {
        e = cyw43_wifi_join(&cyw43_state, strlen(g_cfg.ssid),
                            (const uint8_t *)g_cfg.ssid,
                            key ? strlen(key) : 0,
                            (const uint8_t *)(key ? key : ""), auth, bssid,
                            channel);
    } else {
        e = cyw43_arch_wifi_connect_async(g_cfg.ssid, key, auth);
    }
    if (e != 0) {
        snprintf(err, errcap, "connect start failed (%d)", e);
        return false;
    }
    g_netState = NET_CONNECTING;
    g_netDeadline = make_timeout_time_ms(25000);
    printf("net: joining \"%s\" (%s)\r\n", g_cfg.ssid, sta_auth_name(auth));
    err[0] = '\0';
    return true;
}

bool net_start(void) {
    if (!g_cfg.ssid[0]) { g_netState = NET_OFF; return false; }
    char err[48];
    if (!sta_begin_join(nullptr, 0, err, sizeof err)) {
        printf("!! wifi %s; retrying\r\n", err);
        net_schedule_retry();
        return false;
    }
    return true;
}

/* Replace the driver's DHCP addressing with cfg.ip/gw/netmask.
 * Idempotent; false while netif_default has not materialized yet.
 * The resolver is handled separately by net_apply_dns(). */
bool net_apply_static(void) {
    bool done = false;
    cyw43_arch_lwip_begin();
    struct netif *n = netif_default;
    if (n != NULL &&
        ip4_addr_get_u32(netif_ip4_addr(n)) != lwip_htonl(g_cfg.ip)) {
        ip4_addr_t ip, mk, gw;
        ip4_addr_set_u32(&ip, lwip_htonl(g_cfg.ip));
        ip4_addr_set_u32(&mk, lwip_htonl(g_cfg.netmask));
        ip4_addr_set_u32(&gw, lwip_htonl(g_cfg.gw));
        dhcp_stop(n);
        netif_set_down(n);
        netif_set_addr(n, &ip, &mk, &gw);
        netif_set_up(n);
        done = true;
    }
    cyw43_arch_lwip_end();
    return done;
}

/* Pin lwIP's first DNS server to the operator's choice, called on every
 * network tick once the link is up:
 *   cfg.dns set   -> that resolver wins, re-asserted every second so a
 *                    DHCP renew cannot quietly replace it mid-job;
 *   cfg.dns unset -> the DHCP lease's resolver stands while dhcp, and a
 *                    static address falls back to the gateway (the usual
 *                    home-office forwarder).  0 means "not ours to set",
 *                    so we never clobber what DHCP installed. */
void net_apply_dns(void) {
    uint32_t want = g_cfg.dns ? g_cfg.dns : (g_cfg.ip ? g_cfg.gw : 0);
    if (!want)
        return;
    ip_addr_t a;
    IP_ADDR4(&a, (want >> 24) & 255, (want >> 16) & 255, (want >> 8) & 255,
             want & 255);
    cyw43_arch_lwip_begin();
    dns_setserver(0, &a);
    cyw43_arch_lwip_end();
}

/* The search socket is created by mdns_resp_init, and the response
 * handler dereferences the host struct, so the netif must be added
 * before a browse. No service is registered: the card answers
 * iw-pico.local and does not advertise a printer. */
static bool g_mdnsInited = false;

/* Auto-discover once the link has been up for a few seconds and no
 * queue is saved. IDLE -> WAIT (settle) -> DONE. Clearing the URI, or
 * the link dropping, arms it again. */
enum { DISC_IDLE = 0, DISC_WAIT = 1, DISC_DONE = 2 };
static int g_discAuto = DISC_IDLE;
static int g_uriWasSet = 0;
static absolute_time_t g_discAutoAt;
void discover_autostart(void);

void mdns_on_link(void) {
    int active;
    if (!netif_default)
        return;
    cyw43_arch_lwip_begin();
    if (!g_mdnsInited) {
        mdns_resp_init();
        g_mdnsInited = true;
    }
    active = mdns_resp_netif_active(netif_default);
    if (!active) {
        err_t e = mdns_resp_add_netif(netif_default, "iw-pico");
        if (e != ERR_OK)
            printf("mdns: add_netif failed (%d)\r\n", (int)e);
    }
    cyw43_arch_lwip_end();
}

void mdns_off_link(void) {
    if (!g_mdnsInited || !netif_default)
        return;
    cyw43_arch_lwip_begin();
    if (mdns_resp_netif_active(netif_default))
        mdns_resp_remove_netif(netif_default);
    cyw43_arch_lwip_end();
}

void net_down_msg(const char *why) {
    printf("net: %s; retrying\r\n", why);
    g_discAuto = DISC_IDLE;
    mdns_off_link();
    iw_lwip_close_all();   // no pcb may outlive the netif
    g_staticApplied = false;
    net_schedule_retry();
}

/* 1 Hz tick from the main loop. */
/* cyw43 link status -> short words, so a failed join says what the
 * radio actually saw instead of guessing. */
static const char *link_word(int ls) {
    switch (ls) {
    case CYW43_LINK_DOWN:   return "idle";
    case CYW43_LINK_JOIN:   return "still scanning/associating";
    case CYW43_LINK_NOIP:   return "associated, waiting ip";
    case CYW43_LINK_UP:     return "up";
    case CYW43_LINK_FAIL:   return "AP rejected join (wpa3-only/pmf/psk?)";
    case CYW43_LINK_NONET:  return "ssid not found (5ghz-only/hidden/typo?)";
    case CYW43_LINK_BADAUTH: return "auth failed (check password)";
    default:                return "unknown";
    }
}

/* While a join sits at CYW43_LINK_JOIN, the raw driver bits say which
 * rung of the ladder the AP last acknowledged:
 * scan -> (0x200) auth -> (0x400) assoc -> (0x800) keyed. */
static const char *stall_step(uint32_t js) {
    if (!(js & 0x0200)) return "auth never acked";
    if (!(js & 0x0400)) return "assoc never acked (pmf-required?)";
    return "handshake stuck (eapol blocked?)";
}

/* A stalled or rejected PSK join tries the next suite.  Back off hard
 * only after wpa2, wpa3-sae and wpa2-mixed have each failed once. */
void sta_advance_auth(void) {
    if (!g_cfg.psk[0]) return;
    g_authTry++;
    if ((g_authTry % kAuthSuites) != 0)
        g_netBackoffMs = 3000;
    else if (g_netBackoffMs < 30000)
        g_netBackoffMs = 30000;
}

void net_tick(void) {
    if (!g_cyw43Inited) {
        if (g_cfg.ssid[0] && time_reached(g_netRetry)) net_start();
        return;
    }
    /* cyw43_tcpip_link_status, not cyw43_wifi_link_status: the latter only
     * reports join progress.  When a join completes the driver resets its
     * join state to 0x0001 (same value as "join just started"), so the
     * wifi-only call can never say UP and a successful association reads
     * as a stalled join.  The tcpip variant adds UP / NOIP from the netif. */
    int ls = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
    switch (g_netState) {
    case NET_OFF:
        if (g_cfg.ssid[0] && time_reached(g_netRetry)) net_start();
        break;
    case NET_CONNECTING:
        if (ls == CYW43_LINK_UP || ls == CYW43_LINK_NOIP) {
            g_netState = NET_LINKED;
            g_netBackoffMs = 3000;
            g_netDeadline = make_timeout_time_ms(15000);
            printf("net: associated (%s); %s\r\n",
                   sta_auth_name(sta_auth_type()),
                   g_cfg.ip ? "static ip" : "dhcp");
        } else if (ls == CYW43_LINK_BADAUTH) {
            const char *was = sta_auth_name(sta_auth_type());
            sta_advance_auth();
            char why[80];
            snprintf(why, sizeof why, "auth failed on %s (check password), next %s",
                     was, sta_auth_name(sta_auth_type()));
            net_down_msg(why);
        } else if (ls == CYW43_LINK_NONET) {
            net_down_msg("ssid not found (5ghz-only/hidden/wrong ssid)");
        } else if (time_reached(g_netDeadline)) {
            char why[96];
            if (ls == CYW43_LINK_JOIN) {
                cyw43_arch_lwip_begin();
                uint32_t js = cyw43_state.wifi_join_state;
                cyw43_arch_lwip_end();
                const char *was = sta_auth_name(sta_auth_type());
                sta_advance_auth();
                snprintf(why, sizeof why, "no join (%s 0x%04x on %s), next %s",
                         stall_step(js), (unsigned)js, was,
                         sta_auth_name(sta_auth_type()));
            } else {
                snprintf(why, sizeof why, "no join (%s)", link_word(ls));
            }
            net_down_msg(why);
        }
        break;
    case NET_LINKED:
        if (g_cfg.ip) {
            if (net_apply_static()) g_staticApplied = true;
        }
        net_apply_dns();  /* static: gateway fallback; set: operator choice */
        if (iw_lwip_net_ready()) {
            g_netState = NET_UP;
            mdns_on_link();
            const ip4_addr_t *a = netif_ip4_addr(netif_default);
            printf("net: up %d.%d.%d.%d\r\n", (int)ip4_addr1(a),
                   (int)ip4_addr2(a), (int)ip4_addr3(a), (int)ip4_addr4(a));
        } else if (ls != CYW43_LINK_UP && ls != CYW43_LINK_NOIP) {
            net_down_msg("link lost");
        } else if (time_reached(g_netDeadline)) {
            net_down_msg("no address (dhcp timeout)");
        }
        break;
    case NET_UP:
        /* Re-assert after the DHCP daemon is done (a renew overwrites
         * dns_servers[0] with the leased resolver) and pick up a
         * `net dns <ipv4>` typed while the link was already up. */
        net_apply_dns();
        if (ls != CYW43_LINK_UP || !iw_lwip_net_ready())
            net_down_msg("link lost");
        else
            discover_autostart();
        break;
    }
}

/* ---------------- geometry ---------------------------------------------- */
pwg::PageGeom make_geom(const BandPaper &band, const iw_cfg &cfg) {
    pwg::PageGeom g{};
    g.dpi = band.dpi();
    g.widthPx = band.widthPx();
    g.heightPx = band.heightPx();
    /* srgb24 keeps the four ribbon planes. gray8 flattens every
     * ribbon color to black. Which one is in force comes from the
     * color mode (see iw_cfg_effective_pwg). */
    g.color = iw_cfg_effective_pwg(&cfg) == 2 && band.planes() == 4;
    if (cfg.page_size == BandPaper::PAGE_A4) {
        g.widthPt = 595;
        g.heightPt = 842;
        g.mediaName = "iso_a4_210x297mm";
    } else {
        g.widthPt = 612;
        g.heightPt = 792;
        g.mediaName = "na_letter_8.5x11in";
    }
    return g;
}

/* Job-stream transport: lwIP slot 0, held for the device's lifetime.
 * iw_lwip_acquire cannot fail at boot (console `test` takes slot 1 only
 * while it runs). */
iw_transport *g_net = nullptr;

/* Job-stream TLS auto-detection state (see tls_autodetect). */
bool g_tlsProbed = false;
absolute_time_t g_tlsProbeNext;

/* Rows one input byte can ink (BandPaper::burstRowsFor), for backpressure. */
int g_burstRows = 64;

/* Bring band/printer/jobstream in line with g_cfg. */
bool reinit_dev(bool full) {
    if (full) {
        BandPaper::Params p;
        p.dpi = g_cfg.dpi;
        p.size = g_cfg.page_size ? BandPaper::PAGE_A4 : BandPaper::PAGE_LETTER;
        p.color = iw_cfg_effective_pwg(&g_cfg) == 2;
        p.rollback = g_cfg.rollback_rows ? g_cfg.rollback_rows : 384;
        bool ok = false;
        for (int slots : {768, 512, 384, 256, 192, 128, 96, 64, 48, 32}) {
            p.ringSlots = slots;
            // validParams wants ringSlots >= 2*rollback + 2; color keeps
            // four planes per row, so the ladder shrinks the ring first.
            // At 720 dpi color reaches the tail of the ladder (~4.6 KB
            // per row slot); mono still lands near the top.
            p.rollback = MIN(p.rollback, slots / 2 - 1);
            if (BandPaper::validParams(p) &&
                BandPaper::arenaBytes(p) <= sizeof g_bandArena &&
                g_band.init(p, g_bandArena, sizeof g_bandArena)) {
                ok = true;
                break;
            }
        }
        if (!ok) {
            printf("!! band paper init failed (dpi=%u color=%s)\r\n", g_cfg.dpi,
                   g_cfg.color_mode ? "color" : "mono");
            return false;
        }
        g_geom = make_geom(g_band, g_cfg);
        g_burstRows = BandPaper::burstRowsFor(g_cfg.dpi);
    }
    g_printer->setAutoLineFeed(g_cfg.auto_lf != 0);
    g_tlsProbed = false;
    g_tlsProbeNext = make_timeout_time_ms(0);
    if (!g_jobs.begin(g_net, g_cfg.ipp_uri, g_jsRing, sizeof g_jsRing,
                      g_jsScratch, sizeof g_jsScratch))
        printf("!! bad ipp uri '%s' (printing disabled)\r\n", g_cfg.ipp_uri);
    return true;
}

/* ---------------- console bindings --------------------------------------- */
/* Terminal-safe line endings.  Multi-line reports (status, help, scan)
 * carry bare LFs in their format strings; a serial terminal interprets LF
 * as "next line, same column", so those stair-step.  Every LF -- embedded
 * or trailing -- leaves as CRLF; the Apple II data path never passes
 * through here (it goes byte-for-byte to the print engine). */
void console_puts(void *, const char *msg) {
    char prev = 0;
    for (const char *p = msg; *p; p++) {
        if (*p == '\n' && prev != '\r')
            putchar('\r');
        putchar(*p);
        prev = *p;
    }
    if (prev != '\n')
        fputs("\r\n", stdout);
}

/* Full radio restart on any networking change (ssid, psk, country, ip
 * mode).  Runs from a console command — a one-off stall is fine. */
void net_restart(void) {
    iw_lwip_close_all();
    if (g_cyw43Inited) {
        cyw43_arch_deinit();
        g_cyw43Inited = false;
    }
    g_netState = NET_OFF;
    g_netBackoffMs = 3000;
    g_authTry = 0;
    g_staticApplied = false;
    if (g_cfg.ssid[0]) {
        net_start();
    } else {
        g_netRetry = make_timeout_time_ms(0);
        printf("net: disabled (set ssid to enable)\r\n");
    }
}

void console_after_change(void *, bool full) {
    /* The console mutates g_cfg in place; diff the networking fields so
     * radio-only changes do not force a band-paper rebuild, and vice
     * versa. */
    static iw_cfg shadow;
    static bool shadowInit = false;
    bool first = !shadowInit;
    bool netChanged = !shadowInit ||
                      memcmp(shadow.ssid, g_cfg.ssid, sizeof g_cfg.ssid) ||
                      memcmp(shadow.psk, g_cfg.psk, sizeof g_cfg.psk) ||
                      memcmp(shadow.country, g_cfg.country,
                             sizeof g_cfg.country) ||
                      shadow.ip != g_cfg.ip || shadow.gw != g_cfg.gw ||
                      shadow.netmask != g_cfg.netmask;
    shadow = g_cfg;
    shadowInit = true;
    if (netChanged && !first)
        net_restart();
    reinit_dev(full);
}

void console_reboot(void *) {
    watchdog_hw->scratch[0] = kRebootMagic;  // tells the next boot this was on purpose
    watchdog_enable(50, true);
    for (;;)
        ;
}

void status_extra(void *, char *out, size_t cap) {
    board_stats_t bs;
    board_stats(&bs);
    uint64_t up = time_us_64() / 1000000ull;
    const char *ns;
    char ipstr[20] = "";
    switch (g_netState) {
    case NET_CONNECTING: ns = "joining"; break;
    case NET_LINKED:     ns = "no ip";   break;
    case NET_UP:
        ns = "up";
        if (netif_default) {
            const ip4_addr_t *a = netif_ip4_addr(netif_default);
            snprintf(ipstr, sizeof ipstr, " %d.%d.%d.%d", (int)ip4_addr1(a),
                     (int)ip4_addr2(a), (int)ip4_addr3(a), (int)ip4_addr4(a));
        }
        break;
    default:             ns = "off";    break;
    }
    snprintf(out, cap,
             "build %u %s %s  up %llus  rx %lu  band live %d  queued %d  "
             "drop p%lu/i%lu\n"
             "net %s%s  tls %s  sent %u  failed %u  last http %u/0x%04x  ring %d  "
             "max rx gap %lu ms  max tdre-low %lu ms\n"
             "ssc: st-rd %lu busy %lu streak %lu  wr %lu overrun %lu  rd %lu  "
             "cmd %02x(x%lu) ctl %02x(x%lu) rst %lu  "
             "apple waited: worst %lu ms, %lu stretches >=100ms\n"
             "apple quiet gaps (no bytes, >=40ms): 40-90:%lu 90-130:%lu 130-300:%lu >300:%lu worst %lu ms\n"
             "data bytes: %lu ctrl-G(07/87) %lu bit7-set %lu\n"
             "sys: boot %s  heap free %lu min %lu",
             (unsigned)IW_BUILD_NUM, IW_BUILD_DATE, IW_BUILD_GIT,
             (unsigned long long)up, (unsigned long)g_rxBytes,
             g_band.liveRows(), g_band.pagesQueued(),
             (unsigned long)g_band.droppedPages(),
             (unsigned long)g_band.droppedInkRows(), ns, ipstr,
             g_jobs.tls() ? "on" : "off",
             (unsigned)g_jobs.pagesSent(), (unsigned)g_jobs.pagesFailed(),
             (unsigned)g_jobs.lastStatus(), (unsigned)g_jobs.lastIppStatus(),
             (int)g_jobs.ringPending(), (unsigned long)g_maxPumpGapMs, (unsigned long)g_maxStallMs,
             (unsigned long)bs.status_reads, (unsigned long)bs.tdre_low,
             (unsigned long)bs.worst_streak, (unsigned long)bs.data_writes,
             (unsigned long)bs.overruns, (unsigned long)bs.data_reads,
             (unsigned)bs.cmd, (unsigned long)bs.cmd_writes, (unsigned)bs.ctl,
             (unsigned long)bs.ctl_writes, (unsigned long)bs.resets,
             (unsigned long)(bs.worst_busy_us / 1000), (unsigned long)bs.long_cnt,
             (unsigned long)g_quietBin[0], (unsigned long)g_quietBin[1],
             (unsigned long)g_quietBin[2], (unsigned long)g_quietBin[3],
             (unsigned long)g_quietWorstMs, (unsigned long)bs.data_writes,
             (unsigned long)bs.bell_bytes, (unsigned long)bs.high_bytes, g_bootReason,
             (unsigned long)heap_free_now(), (unsigned long)g_minHeapFree);
}

iw_console g_console;

/* ---------------- Apple II in-band control trigger ------------------------
 * From the Apple II:
 *     PRINT CHR$(27);"~S"
 * The resulting ESC '~' 'S' is consumed here and never reaches the print
 * engine: instead, a status page goes through the normal pipeline (own IPP
 * job, own sheet).  That is the closest thing to "opening the control panel"
 * from the Apple II -- the printer slot is write-only, so a full interactive
 * console would need full-duplex terminal-mode card emulation (see
 * docs/apple2-guide.md).
 * Bytes borrowed for a partial match are re-emitted verbatim if the
 * sequence does not complete; ordinary escape sequences (ESC @, ESC P, ...)
 * pass through byte-for-byte. */
int g_escSt = 0;  // 0 idle, 1 saw ESC, 2 saw ESC '~'
bool g_statusPageReq = false;

/* One byte of the Apple II stream into the ImageWriter decoder.  Returns
 * true if any byte reached the engine (a held partial match does not count
 * yet), which keeps g_rxActive honest for a stream that is pure trigger. */
bool pump_apple_byte(uint8_t b) {
    bool wrote = false;
    if (g_escSt == 1) {
        if (b == '~') {
            g_escSt = 2;
            return false;  // keep ESC and '~' pending
        }
        g_escSt = 0;
        static const uint8_t esc = 0x1b;
        g_printer->write(&esc, 1);  // false alarm: it was real ink
        wrote = true;
    } else if (g_escSt == 2) {
        g_escSt = 0;
        if (b == 'S') {
            g_statusPageReq = true;  // complete: swallow all three bytes
            return false;
        }
        static const uint8_t esc_tilde[2] = {0x1b, '~'};
        g_printer->write(esc_tilde, 2);
        wrote = true;
    }
    if (b == 0x1b && g_printer->atGround()) {
        /* Might be ESC @ ... or the start of a trigger.  Only between
         * commands: inside ESC G/g/V/ESC & custom-glyph data a 0x1B byte
         * followed by '~' 'S' is bitmap, not a command, and must reach the
         * decoder untouched. */
        g_escSt = 1;
        return wrote;
    }
    g_printer->write(&b, 1);
    return true;
}

/* Print the `status` report as its own sheet.  A user page in progress is
 * closed first (it prints as its own job); the next byte starts a fresh
 * page.  Line ends use plain CR when the emulated autoLF DIP is on -- the
 * engine feeds the line itself -- and CR+LF otherwise. */
void print_status_page() {
    static char txt[2000];
    iw_console_status_text(&g_console, txt, sizeof txt);
    static const char cr[1] = {'\r'};
    static const char crlf[2] = {'\r', '\n'};
    const char *eol;
    size_t eoln;
    if (g_cfg.auto_lf) {
        eol = cr;
        eoln = 1;
    } else {
        eol = crlf;
        eoln = 2;
    }
    if (g_rxActive) {
        g_rxActive = false;
        g_printer->finish();
        g_band.finish();
        g_printer->newPage();
    }
    char *p = txt;
    while (*p) {
        char *q = strchr(p, '\n');
        size_t len = q ? (size_t)(q - p) : strlen(p);
        size_t off = 0;
        while (off < len) {  // 132-column page: wrap, never clip
            size_t take = len - off > 128 ? 128 : len - off;
            g_printer->write((const uint8_t *)p + off, take);
            off += take;
            if (off < len)
                g_printer->write((const uint8_t *)eol, eoln);
        }
        g_printer->write((const uint8_t *)eol, eoln);
        if (!q)
            break;
        p = q + 1;
    }
    static const uint8_t ff = 0x0c;  // form feed: status goes now
    g_printer->write(&ff, 1);
    g_printer->finish();
    g_band.finish();
    g_printer->newPage();
}

/* Step 1 of the main loop, also run from blocking network waits (see
 * wait_hook): Apple II bytes -> ImageWriter decoder.  Stops draining when
 * the band ring fills: TDRE then clears in ser_status and the Apple II
 * driver waits, which is the whole backpressure story.  g_burstRows
 * (BandPaper::burstRowsFor) is the worst case one byte can add to the ring:
 * a CR inks a line below the line feeds that preceded it.  Checked before
 * every byte. */
void pump_apple_fifo(int64_t now) {
    /* Bytes already waiting when we get here, and a long gap since the
     * last visit: the loop was blocked (connect, TLS, page encode) while
     * the Apple II waited with TDRE low.  Reported by `status`. */
    if (g_lastPumpUs && multicore_fifo_rvalid()) {
        int64_t gap = now - g_lastPumpUs;
        if (gap > 0 && (uint64_t)(gap / 1000) > g_maxPumpGapMs)
            g_maxPumpGapMs = (uint32_t)(gap / 1000);
        if (gap >= 250000)
            g_trace.record('S', (int)(gap / 1000), 0);
    }
    {   /* The Apple II's own view: a long run of "transmitter busy" polls. */
        board_stats_t bs;
        board_stats(&bs);
        if (bs.long_cnt != g_seenLongCnt) {
            g_seenLongCnt = bs.long_cnt;
            g_trace.record('W', (int)(bs.long_us / 1000), (int)bs.long_polls);
        }
    }
    int got = 0;
    bool inked = false;
    while (got < 64 && multicore_fifo_rvalid() &&
           !g_band.backpressured(g_burstRows)) {
        uint8_t b = (uint8_t)multicore_fifo_pop_blocking();
        inked |= pump_apple_byte(b);
        g_rxBytes++;
        got++;
    }
    /* How long the Apple II saw TDRE low (FIFO full, nothing popped). */
    if (got) {
        if (g_noPopSinceUs) {
            int64_t dur = (now - g_noPopSinceUs) / 1000;
            if (dur >= 250)
                g_trace.record('B', (int)dur, 0);
            if ((uint64_t)dur > g_maxStallMs)
                g_maxStallMs = (uint32_t)dur;
            g_noPopSinceUs = 0;
        }
    } else if (multicore_fifo_rvalid() && !g_noPopSinceUs) {
        g_noPopSinceUs = now;
    }
    if (got) {
        if (g_lastByteUs && !g_noPopSinceUs) {
            int64_t q = (now - g_lastByteUs) / 1000;
            if (q >= 40) {
                g_trace.record('I', (int)q, 0);
                g_quietBin[q < 90 ? 0 : q < 130 ? 1 : q < 300 ? 2 : 3]++;
                if ((uint32_t)q > g_quietWorstMs)
                    g_quietWorstMs = (uint32_t)q;
            }
        }
        g_lastByteUs = now;
        g_lastRxUs = now;
        if (inked)
            g_rxActive = true;
    } else if (multicore_fifo_rvalid() || g_band.backpressured(g_burstRows)) {
        /* Bytes are waiting but not being taken, or the ring is full and
         * the Apple II is stalled on TDRE with the FIFO already drained.
         * Either way it is still sending.  Without this the 8 s idle
         * timer fires mid-document and breaks the page early. */
        g_lastRxUs = now;
    }
    g_lastPumpUs = now;
}

/* Run by the transport while a DNS lookup or TCP/TLS connect waits: a TLS
 * handshake takes seconds, and the Apple II must not see the serial port
 * frozen that long (graphics programs time out and beep).  The ring absorbs
 * what the program sends meanwhile; backpressure still applies once full. */
void wait_hook(void) {
    static int64_t lastSample = 0;
    int64_t t = (int64_t)time_us_64();
    if (t - lastSample > 50000) {
        lastSample = t;
        sample_heap();
    }
    pump_apple_fifo(t);
}

void trace_event(void *, char tag, int a, int b) {
    g_trace.record(tag, a, b);
}

void console_trace(void *, const char *arg) {
    if (!strcmp(arg, "on")) {
        g_trace.arm(true);
        console_puts(nullptr, "trace: recording; print from the Apple II, then `trace dump`");
    } else if (!strcmp(arg, "off")) {
        g_trace.arm(false);
        console_puts(nullptr, "trace: stopped (kept for dump)");
    } else if (!strcmp(arg, "ssc")) {
        board_stats_t bs;
        board_stats(&bs);
        char l[160];
        int n = snprintf(l, sizeof l, "regs rd:");
        for (int i = 0; i < 16; i++)
            if (bs.reg_rd[i])
                n += snprintf(l + n, sizeof l - n, " %X=%lu", i, (unsigned long)bs.reg_rd[i]);
        n += snprintf(l + n, sizeof l - n, "  wr:");
        for (int i = 0; i < 16; i++)
            if (bs.reg_wr[i])
                n += snprintf(l + n, sizeof l - n, " %X=%lu", i, (unsigned long)bs.reg_wr[i]);
        console_puts(nullptr, l);
        snprintf(l, sizeof l, "data bytes: %lu total, %lu with bit7 set, %lu are Ctrl-G (07/87)",
                 (unsigned long)bs.data_writes, (unsigned long)bs.high_bytes,
                 (unsigned long)bs.bell_bytes);
        console_puts(nullptr, l);
        /* ROM coverage: contiguous runs of fetched 8-byte blocks. */
        auto runs = [&](const char *name, const uint8_t *seen, int nblk, unsigned base) {
            char r[200];
            int m = snprintf(r, sizeof r, "%s fetched:", name);
            int i = 0;
            while (i < nblk && m < (int)sizeof r - 24) {
                if (!seen[i]) { i++; continue; }
                int j = i;
                while (j + 1 < nblk && seen[j + 1]) j++;
                m += snprintf(r + m, sizeof r - m, " %04X-%04X", base + i * 8,
                              base + j * 8 + 7);
                i = j + 1;
            }
            console_puts(nullptr, r);
        };
        runs("Cn00 page", bs.sel_seen, 32, 0xC100);
        runs("C800 space", bs.strb_seen, 256, 0xC800);
    } else if (!strcmp(arg, "dump")) {
        char hdr[160];
        snprintf(hdr, sizeof hdr,
                 "trace: %d events%s  (CR(af)=auto-LF armed, LF(pend)=LF closes a CR, "
                 "feed=dots>y)",
                 g_trace.count(), g_trace.overflowed() ? " (buffer full, tail lost)" : "");
        console_puts(nullptr, hdr);
        g_trace.dump([](const char *line) { console_puts(nullptr, line); });
        console_trace(nullptr, "ssc");
    } else {
        console_puts(nullptr, "usage: trace on | off | dump | ssc");
    }
}

/* ---------------- USB console line editor -------------------------------- */
void console_poll() {
    static char line[128];
    static size_t len = 0;
    int ch = getchar_timeout_us(0);
    if (ch == PICO_ERROR_TIMEOUT)
        return;
    if (ch == '\r' || ch == '\n') {
        printf("\r\n");
        line[len] = '\0';
        iw_console_exec(&g_console, line);
        len = 0;
    } else if (ch == 8 || ch == 127) {  // BS / DEL
        if (len) {
            len--;
            printf("\b \b");
        }
    } else if (ch == 3) {  // Ctrl-C: abort line
        printf("^C\r\n");
        len = 0;
    } else if (ch >= 32 && ch < 127 && len < sizeof line - 1) {
        line[len++] = (char)ch;
        putchar(ch);  // local echo; USB-CDC has no echo of its own
    }
}

/* Apple II /RESET is asserted low (a2pico2.c stops the PIO SMs on the
 * falling edge and calls board.c's reset handler; we must not replace that
 * single handler).  Reading the pin from core 0 is side-effect free and
 * lets us discard replies the host will never read.  Ink state survives:
 * a reset mid-page just ends with the idle flush. */
constexpr int kPinReset = 27;  // GPIO_RESET in pico/a2pico/a2pico2.pio

void check_a2_reset() {
    static bool was_asserted = true;  // boots with /RESET asserted
    bool asserted = !gpio_get(kPinReset);
    if (asserted && !was_asserted) {
        g_rxActive = false;
        g_escSt = 0;        // a half-received ESC ~ S dies with the old session
        g_statusPageReq = false;
        uint8_t b;
        while (g_printer->takeReply(&b, 1))
            ;
    }
    was_asserted = asserted;
}

/* ---------------- console `test` and `sample` ----------------------------
 * Both run inline in the main loop on operator command and may block for
 * a few seconds (DNS + TCP + HTTP); the Apple II only sees TDRE drop.
 * They feed the watchdog throughout. */

/* Minimal IPP Get-Printer-Attributes body (RFC 8011 4.2, op 0x000B).
 * `test` only checks the HTTP status. `ipp find` also reads the reply
 * body, so the request asks for the attributes that walk cares about.
 * Further requested-attributes values use an empty name (1setOf). */
size_t build_get_attrs(uint8_t *b, size_t cap, const char *uri) {
    struct Attr {
        uint8_t tag;
        const char *name;
        const char *val; /* NULL => value is uri */
        size_t vlen;
    };
    /* value-tag byte doubles as the syntax tag: 0x47 charset,
     * 0x48 natural-language, 0x45 uri, 0x44 keyword (RFC 8010 4.2.14). */
    static const Attr attrs[] = {
        {0x47, "attributes-charset", "utf-8", 5},
        {0x48, "attributes-natural-language", "en", 2},
        {0x45, "printer-uri", nullptr, 0},
        {0x44, "requested-attributes", "printer-uri-supported", 21},
        {0x44, "", "printer-make-and-model", 22},
        {0x44, "", "document-format-supported", 26},
        {0x44, "", "pwg-raster-document-type-supported", 35},
    };
    size_t ulen = strlen(uri);
    size_t n = 0;
    size_t need = 9 + 1 + 1;
    for (const Attr &a : attrs) {
        size_t vl = a.val ? a.vlen : ulen;
        need += 1 + 2 + strlen(a.name) + 2 + vl;
    }
    if (ulen > 255 || cap < need) return 0;
    auto put16 = [&b, &n](uint16_t v) {
        b[n++] = (uint8_t)(v >> 8);
        b[n++] = (uint8_t)v;
    };
    auto putstr = [&b, &n, &put16](const char *s, size_t len) {
        put16((uint16_t)len);
        memcpy(b + n, s, len);
        n += len;
    };
    put16(0x0101);                       /* version 1.1 */
    put16(0x000B);                       /* Get-Printer-Attributes */
    put16(0); put16(1);                  /* request id 1 */
    b[n++] = 0x01;                       /* begin-attribute-group */
    for (const Attr &a : attrs) {
        b[n++] = a.tag;
        putstr(a.name, strlen(a.name));
        if (a.val) putstr(a.val, a.vlen);
        else putstr(uri, ulen);
    }
    b[n++] = 0x03;                       /* end-of-attributes */
    return n;
}

/* Write it all or die trying (bounded). */
bool net_write_all(iw_transport *t, const uint8_t *data, size_t len,
                   uint32_t budgetMs) {
    absolute_time_t dl = make_timeout_time_ms(budgetMs);
    size_t off = 0;
    while (off < len) {
        iw_err w = t->write(t, data + off, len - off);
        if (w == IW_OK) return true; /* transport is all-or-nothing */
        if (w != IW_EAGAIN) return false;
        if (time_reached(dl)) return false;
        sleep_ms(2);
        watchdog_update();
        wait_hook();
    }
    return true;
}

/* console `scan`: active 2.4 GHz survey.  The result callback may fire
 * from async-pool context, so it only appends to static data; the main
 * loop formats the report after the scan finishes. */
namespace {
struct ScanSlot {
    uint8_t bssid[6];
    char ssid[40];
    int ch;
    int rssi;
    bool open_net;
};
struct ScanState {
    ScanSlot slot[8];
    int n;
    int dup_skip;
};
ScanState g_scan;

int scan_cb(void *, const cyw43_ev_scan_result_t *r) {
    ScanState &s = g_scan;
    for (int i = 0; i < s.n; i++)
        if (!memcmp(s.slot[i].bssid, r->bssid, 6)) {
            s.dup_skip++;
            return 0;
        }
    if (s.n >= 8) {
        s.dup_skip++;
        return 0;
    }
    ScanSlot &sl = s.slot[s.n++];
    memcpy(sl.bssid, r->bssid, 6);
    int j = 0;
    for (uint8_t k = 0; k < r->ssid_len && j < 32; k++) {
        char c = (char)r->ssid[k];
        sl.ssid[j++] = (c >= 32 && c < 127) ? c : '?';
    }
    sl.ssid[j] = '\0';
    sl.ch = r->channel;
    sl.rssi = r->rssi;
    sl.open_net = (r->auth_mode == 0);
    return 0;
}
}  // namespace

bool console_scan(void *, char *out, size_t cap) {
    if (!net_ensure_radio()) {
        snprintf(out, cap, "scan: cyw43 unavailable");
        return false;
    }
    /* The wl must be idle to scan: stop any join attempt and park the
     * connect state machine; net_tick rejoins a few seconds later. */
    sta_quiesce();
    g_netState = NET_OFF;

    memset(&g_scan, 0, sizeof g_scan);
    cyw43_wifi_scan_options_t opts;
    memset(&opts, 0, sizeof opts);   /* ssid_len 0 = all, active */
    int e = cyw43_wifi_scan(&cyw43_state, &opts, NULL, scan_cb);
    if (e != 0) {
        snprintf(out, cap, "scan: start failed (%d)", e);
        net_schedule_retry();
        return false;
    }
    absolute_time_t until = make_timeout_time_ms(9000);
    while (cyw43_wifi_scan_active(&cyw43_state) && !time_reached(until)) {
        watchdog_update();
        sleep_ms(5);
    }
    bool timed = cyw43_wifi_scan_active(&cyw43_state);
    g_netBackoffMs = 3000;   /* user-initiated probe: rejoin promptly */
    net_schedule_retry();

    int off = snprintf(out, cap, "scan: %d %s%s", g_scan.n,
                       g_scan.n == 1 ? "network" : "networks",
                       timed ? " (scan incomplete)" : "");
    if (off < 0) off = 0;
    if ((size_t)off > cap - 1) off = (int)cap - 1;
    for (int i = 0; i < g_scan.n; i++) {
        if ((size_t)off >= cap - 1) {
            snprintf(out + cap - 5, 5, " ...");
            off = (int)cap - 1;
            break;
        }
        ScanSlot &sl = g_scan.slot[i];
        off += snprintf(out + off, cap - (size_t)off,
                        "\r\n  %d %s%s%s ch%d %+ddBm %s", i + 1,
                        sl.ssid[0] ? "\"" : "<hidden", sl.ssid,
                        sl.ssid[0] ? "\"" : ">", sl.ch, sl.rssi,
                        sl.open_net ? "open" : "secured");
        if (off < 0) off = 0;
        if ((size_t)off > cap - 1) off = (int)cap - 1;
    }
    if (g_scan.n == 0 && (size_t)off < cap - 1)
        snprintf(out + off, cap - (size_t)off, " (2.4ghz only, country chs)");
    else if (g_scan.dup_skip && (size_t)off < cap - 1)
        snprintf(out + off, cap - (size_t)off, " (+%d more)", g_scan.dup_skip);
    return !timed;
}

/* Anchor join: point the driver straight at a scanned bssid+channel,
 * bypassing the firmware's internal scan-and-select that runs inside a
 * regular join.  Diagnoses and dodges join flows that stall silently
 * against an AP the scan sees clearly; net_tick then watches the result
 * through its normal CONNECTING path (25 s, reason lines, retry). */
bool console_join(void *, const char *arg, char *out, size_t cap) {
    if (!g_cfg.ssid[0])
        snprintf(out, cap, "join: ssid not configured");
    else if (!net_ensure_radio())
        snprintf(out, cap, "join: cyw43 unavailable");
    else {
        int n = (arg[0] >= '1' && arg[0] <= '9' && !arg[1]) ? arg[0] - '0'
                                                            : 0;
        if (n < 1 || n > g_scan.n)
            snprintf(out, cap, "join: scan first, then join <1-%d>",
                     g_scan.n);
        else {
            ScanSlot &sl = g_scan.slot[n - 1];
            char err[48];
            if (!sta_begin_join(sl.bssid, (uint32_t)sl.ch, err, sizeof err)) {
                snprintf(out, cap, "join: %s", err);
                g_netBackoffMs = 3000;
                net_schedule_retry();
            } else {
                snprintf(out, cap,
                         "join: %02x:%02x:%02x:%02x:%02x:%02x ch%d %s, "
                         "watching 25 s",
                         sl.bssid[0], sl.bssid[1], sl.bssid[2], sl.bssid[3],
                         sl.bssid[4], sl.bssid[5], sl.ch,
                         sta_auth_name(sta_auth_type()));
            }
        }
    }
    return out[0] != '\0';
}

/* One Get-Printer-Attributes round trip on `t` (plain or TLS per `tls`).
 * Any complete HTTP reply -- even 426 or an IPP error -- is a definitive
 * answer from the printer; only transport failures leave `step` short of
 * PS_REPLY. */
enum ProbeStep { PS_CONNECT_FAIL, PS_NO_REPLY, PS_REPLY };
struct ProbeOut {
    ProbeStep step;
    iw_err connectErr;
    iw_http_resp r;
    bool bad;     /* unparsable HTTP */
    int ms;
    /* Optional IPP body capture. Set before the call; ipp_probe keeps
     * the pointer and writes bodyLen. NULL discards the payload. */
    uint8_t *body;
    size_t bodyCap;
    size_t bodyLen;
};

void ipp_probe(iw_transport *t, bool tls, const char *host, uint16_t port,
               const char *path, const char *uri, ProbeOut *o) {
    uint8_t *grab = o->body;
    size_t grabCap = o->bodyCap;
    memset(o, 0, sizeof *o);
    o->body = grab;
    o->bodyCap = grabCap;
    iw_http_resp_init(&o->r);
    if (o->body && o->bodyCap) {
        o->r.capture = o->body;
        o->r.captureMax =
            o->bodyCap > 65535 ? 65535 : static_cast<uint16_t>(o->bodyCap);
    }
    t->tls = tls ? 1 : 0;
    int64_t t0 = time_us_64();
    o->connectErr = t->connect(t, host, port);
    if (o->connectErr != IW_OK) {
        o->step = PS_CONNECT_FAIL;
        o->ms = (int)((time_us_64() - t0) / 1000);
        return;
    }
    uint8_t body[512];
    size_t blen = build_get_attrs(body, sizeof body, uri);
    char head[320];
    int hn = snprintf(head, sizeof head,
                      "POST %s HTTP/1.1\r\nHost: %s:%u\r\n"
                      "User-Agent: iw-pico\r\n"
                      "Content-Type: application/ipp\r\n"
                      "Content-Length: %u\r\nConnection: close\r\n\r\n",
                      path, host, (unsigned)port, (unsigned)blen);
    bool ok = blen > 0 && hn > 0 && (size_t)hn < sizeof head &&
              net_write_all(t, (const uint8_t *)head, (size_t)hn, 4000) &&
              net_write_all(t, body, blen, 4000);

    absolute_time_t dl = make_timeout_time_ms(8000);
    while (ok && !o->r.complete && !o->bad) {
        uint8_t buf[128];
        int n = t->read(t, buf, sizeof buf);
        if (n > 0) {
            for (int i = 0; i < n && !o->r.complete; i++)
                if (iw_http_resp_byte(&o->r, buf[i]) != IW_OK) {
                    o->bad = true;
                    break;
                }
        } else if (n == 0) {
            break; /* peer closed; complete may already be set */
        } else if (n != IW_EAGAIN || time_reached(dl)) {
            ok = false;
            break;
        } else {
            sleep_ms(2);
            watchdog_update();
            wait_hook();
        }
    }
    o->ms = (int)((time_us_64() - t0) / 1000);
    o->step = (o->r.complete && !o->bad) ? PS_REPLY : PS_NO_REPLY;
    o->bodyLen = o->r.captureLen;
    t->close(t);
}

/* printer-uri for a probe: the configured URI as-is for plain; for TLS
 * the same host:port/path under ipps://, as a CUPS client would send. */
void probe_uri(char *out, size_t cap, bool tls, const char *host,
               uint16_t port, const char *path) {
    if (!tls) {
        snprintf(out, cap, "%s", g_cfg.ipp_uri);
        if (iw_uri_is_tls(out) || strstr(out, "://") == nullptr)
            snprintf(out, cap, "ipp://%s:%u%s", host, (unsigned)port, path);
        return;
    }
    snprintf(out, cap, "ipps://%s:%u%s", host, (unsigned)port, path);
}

/* Job-stream TLS auto-detection state.  A printer that refuses plain IPP
 * answers 426 Upgrade Required (Epson and a growing list of HP/Brother/
 * Canon firmware).  Detection costs one small plain request per boot or
 * URI change, so any printer -- not one specific model -- works with the
 * default `ipp ipp://host/...` setting; `ipp ipps://...` skips it. */
void tls_autodetect(bool idle) {
    if (g_tlsProbed)
        return;
    if (g_jobs.tls()) { /* explicit ipps:// */
        g_tlsProbed = true;
        return;
    }
    if (!time_reached(g_tlsProbeNext))
        return;
    char host[64], path[96], uri[192];
    uint16_t port = 631;
    if (iw_uri_split(g_cfg.ipp_uri, host, sizeof host, &port, path,
                     sizeof path) != IW_OK) {
        g_tlsProbed = true;
        return;
    }
    iw_transport *t = iw_lwip_acquire();
    if (!t)
        return; /* console `test` holds slot 1; retry next page */
    probe_uri(uri, sizeof uri, false, host, port, path);
    ProbeOut o;
    ipp_probe(t, false, host, port, path, uri, &o);
    if (o.step != PS_REPLY) {
        /* Printer asleep/unreachable: don't re-probe on every loop pass. */
        g_tlsProbeNext = make_timeout_time_ms(idle ? 60000 : 10000);
        iw_lwip_release(t);
        return;
    }
    g_tlsProbed = true;
    if (o.r.status == 426) {
        probe_uri(uri, sizeof uri, true, host, port, path);
        ProbeOut o2;
        ipp_probe(t, true, host, port, path, uri, &o2);
        if (o2.step == PS_REPLY) {
            g_jobs.setTls(true);
            printf("net: printer requires TLS (http 426); using ipps\r\n");
        } else {
            printf("net: printer requires TLS but the TLS connect failed "
                   "(%d); retrying later (see `test`)\r\n",
                   (int)o2.connectErr);
            /* Not "plain is fine": the printer may just be waking up.
             * Probe again rather than printing plain into a 426. */
            g_tlsProbed = false;
            g_tlsProbeNext = make_timeout_time_ms(30000);
        }
    }
    iw_lwip_release(t);
}

/* One service at a time, so a request slot stays free. Replies land in
 * g_disc from the lwIP callback while this pumps the Apple II. */
void mdns_browse(const char *service, int tls) {
    u8_t id = 0;
    err_t e;
    absolute_time_t until;
    g_discTls = tls;
    cyw43_arch_lwip_begin();
    e = mdns_search_service(NULL, service, DNSSD_PROTO_TCP, netif_default,
                            iw_mdns_on_answer, nullptr, &id);
    cyw43_arch_lwip_end();
    if (e != ERR_OK) {
        printf("mdns: search %s failed (%d)\r\n", service, (int)e);
        return;
    }
    until = make_timeout_time_ms(3000);
    while (!time_reached(until)) {
        watchdog_update();
        sleep_ms(20);
        wait_hook();
    }
    cyw43_arch_lwip_begin();
    mdns_search_stop(id);
    cyw43_arch_lwip_end();
}

struct FindHit {
    char uri[128];
    char model[64];
    char formats[96];
    char pwg[64];
    int ok;
};

static FindHit g_hit;

/* Probe port 631 the way `ipp find` does. preferTls keeps an ipps queue
 * when the printer advertised one. g_hit holds the attributes. */
bool ipp_find_at(const char *ip, int preferTls, char *err, size_t errCap) {
    static const char *kPaths[] = {"/ipp/print", "/ipp/printer", "/ipp", "/"};
    static uint8_t capBody[IW_IPP_CAPTURE_MAX];
    static iw_ipp_attrs attrs;
    iw_transport *t;
    memset(&g_hit, 0, sizeof g_hit);
    if (err && errCap)
        err[0] = '\0';
    t = iw_lwip_acquire();
    if (!t) {
        if (err)
            snprintf(err, errCap, "find: transport busy");
        return false;
    }
    for (const char *path : kPaths) {
        char probeUri[192];
        char chosen[128];
        snprintf(probeUri, sizeof probeUri, "ipp://%s:631%s", ip, path);
        ProbeOut o{};
        o.body = capBody;
        o.bodyCap = sizeof capBody;
        ipp_probe(t, false, ip, 631, path, probeUri, &o);
        if (o.step == PS_CONNECT_FAIL) {
            if (err)
                snprintf(err, errCap, "find: connect %s:631 failed (%d)", ip,
                         (int)o.connectErr);
            break;
        }
        if (o.step == PS_REPLY && o.r.status == 426) {
            snprintf(probeUri, sizeof probeUri, "ipps://%s:631%s", ip, path);
            o = ProbeOut{};
            o.body = capBody;
            o.bodyCap = sizeof capBody;
            ipp_probe(t, true, ip, 631, path, probeUri, &o);
        }
        if (o.step != PS_REPLY || !o.r.ok)
            continue;
        iw_ipp_walk_attrs(capBody, o.bodyLen, &attrs);
        if (!iw_ipp_pick_queue(&attrs, probeUri, chosen, sizeof chosen)) {
            if (err)
                snprintf(err, errCap, "find: queue URI at %s does not fit", ip);
            break;
        }
        if (preferTls)
            iw_ipp_prefer_tls(&attrs, chosen, sizeof chosen);
        snprintf(g_hit.uri, sizeof g_hit.uri, "%s", chosen);
        snprintf(g_hit.model, sizeof g_hit.model, "%s",
                 attrs.model[0] ? attrs.model : "");
        snprintf(g_hit.formats, sizeof g_hit.formats, "%s", attrs.formats);
        snprintf(g_hit.pwg, sizeof g_hit.pwg, "%s", attrs.pwg);
        g_hit.ok = 1;
        break;
    }
    if (!g_hit.ok && err && err[0] == '\0')
        snprintf(err, errCap, "find: no IPP queue at %s:631", ip);
    iw_lwip_release(t);
    return g_hit.ok != 0;
}

static int disc_count(void) {
    int n = 0;
    for (int i = 0; i < g_disc.n; i++) {
        if (g_disc.slot[i].hasAddr)
            n++;
    }
    return n;
}

/* nth is 0-based among slots that have an address. -1 when absent. */
static int disc_index(int nth) {
    int seen = 0;
    for (int i = 0; i < g_disc.n; i++) {
        if (!g_disc.slot[i].hasAddr)
            continue;
        if (seen == nth)
            return i;
        seen++;
    }
    return -1;
}

static void fmt_ip(const iw_mdns_slot *s, char *ip, size_t cap) {
    snprintf(ip, cap, "%u.%u.%u.%u", s->addr[0], s->addr[1], s->addr[2],
             s->addr[3]);
}

static int append_msg(char *out, size_t cap, int n, const char *fmt, ...) {
    va_list ap;
    if (n < 0)
        n = 0;
    if ((size_t)n >= cap)
        return n;
    va_start(ap, fmt);
    int w = vsnprintf(out + n, cap - (size_t)n, fmt, ap);
    va_end(ap);
    if (w < 0)
        return n;
    return n + w;
}

/* Browse, collapse same-address queues onto the encrypted one, then
 * either list or choose. which empty and no saved URI: one printer is
 * probed with ipp find and returned; several are probed for PWG type
 * and the one that matches color/mono is returned. which "n" probes
 * that printer. Returns true only when uri should be saved. */
bool console_discover(void *, const char *which, char *uri, size_t uriCap,
                      char *out, size_t outCap) {
    static char line[160];
    static char ip[16];
    int active = 0;
    int listed;
    int nmsg = 0;
    int pick = 0;
    if (!iw_lwip_net_ready()) {
        snprintf(out, outCap, "discover: net down (%s)",
                 g_netState == NET_CONNECTING ? "joining"
                 : g_netState == NET_LINKED   ? "no ip"
                                              : "off");
        return false;
    }
    if (g_band.streamActive() || g_jobs.ringPending()) {
        snprintf(out, outCap, "discover: busy (job in flight)");
        return false;
    }
    g_jobs.release();
    mdns_on_link();
    cyw43_arch_lwip_begin();
    active = netif_default && mdns_resp_netif_active(netif_default);
    cyw43_arch_lwip_end();
    if (!active) {
        snprintf(out, outCap, "discover: mDNS did not start");
        return false;
    }
    iw_mdns_table_clear(&g_disc);
    mdns_browse("_ipp", 0);
    mdns_browse("_ipps", 1);
    iw_mdns_collapse(&g_disc);
    listed = disc_count();

    if (which && which[0]) {
        int slot;
        char title[40];
        char err[160];
        for (const char *p = which; *p >= '0' && *p <= '9'; p++)
            pick = pick * 10 + (*p - '0');
        slot = disc_index(pick - 1);
        if (slot < 0) {
            snprintf(out, outCap, "discover: no printer %d", pick);
            return false;
        }
        fmt_ip(&g_disc.slot[slot], ip, sizeof ip);
        if (!ipp_find_at(ip, g_disc.slot[slot].tls, err, sizeof err) ||
            strlen(g_hit.uri) >= uriCap) {
            snprintf(out, outCap, "%s", err[0] ? err : "discover: find failed");
            return false;
        }
        snprintf(uri, uriCap, "%s", g_hit.uri);
        iw_mdns_title(&g_disc.slot[slot], title, sizeof title);
        snprintf(out, outCap, "discover: %s\nfind: %s\n%s",
                 title[0] ? title : ip,
                 g_hit.model[0] ? g_hit.model : "(unknown model)", g_hit.uri);
        return true;
    }

    if (listed == 0) {
        snprintf(out, outCap,
                 "discover: no printers. guest networks often block "
                 "multicast; try ipp find <ip>");
        return false;
    }

    /* A queue is already saved: show the collapsed list and leave it. */
    if (g_cfg.ipp_uri[0]) {
        int shown = 0;
        nmsg = snprintf(out, outCap, "discover: %d (printer already set)",
                        listed);
        for (int i = 0; i < listed; i++) {
            int slot = disc_index(i);
            char title[40];
            if (slot < 0 || !iw_mdns_uri(&g_disc.slot[slot], line, sizeof line))
                continue;
            shown++;
            iw_mdns_title(&g_disc.slot[slot], title, sizeof title);
            nmsg = append_msg(out, outCap, nmsg, "\n%d %s\n  %s", shown,
                              title[0] ? title : "printer", line);
        }
        return false;
    }

    if (listed == 1) {
        int slot = disc_index(0);
        char title[40];
        char err[160];
        fmt_ip(&g_disc.slot[slot], ip, sizeof ip);
        iw_mdns_title(&g_disc.slot[slot], title, sizeof title);
        if (!ipp_find_at(ip, g_disc.slot[slot].tls, err, sizeof err) ||
            strlen(g_hit.uri) >= uriCap) {
            snprintf(out, outCap, "discover: %s\n%s", title[0] ? title : ip,
                     err[0] ? err : "find failed");
            return false;
        }
        snprintf(uri, uriCap, "%s", g_hit.uri);
        nmsg = snprintf(out, outCap, "discover: %s\nfind: %s\n%s",
                        title[0] ? title : ip,
                        g_hit.model[0] ? g_hit.model : "(unknown model)",
                        g_hit.uri);
        if (g_hit.pwg[0])
            append_msg(out, outCap, nmsg, "\npwg: %s", g_hit.pwg);
        return true;
    }

    /* Several printers: probe each, then match gray-only or color. */
    {
        int kinds[IW_MDNS_SLOTS];
        int chosen;
        int wantColor = g_cfg.color_mode != 0;
        char err[80];
        line[0] = '\0';
        nmsg = snprintf(out, outCap, "discover: %d printers, %s", listed,
                        wantColor ? "color" : "mono");
        for (int i = 0; i < listed && i < IW_MDNS_SLOTS; i++) {
            int slot = disc_index(i);
            char title[40];
            kinds[i] = 0;
            if (slot < 0)
                continue;
            iw_mdns_title(&g_disc.slot[slot], title, sizeof title);
            fmt_ip(&g_disc.slot[slot], ip, sizeof ip);
            if (!ipp_find_at(ip, g_disc.slot[slot].tls, err, sizeof err)) {
                nmsg = append_msg(out, outCap, nmsg, "\n%d %s\n  %s", i + 1,
                                  title[0] ? title : ip, err);
                continue;
            }
            kinds[i] = iw_ipp_pwg_kind(g_hit.pwg);
            nmsg = append_msg(out, outCap, nmsg, "\n%d %s\n  pwg: %s", i + 1,
                              title[0] ? title : ip,
                              g_hit.pwg[0] ? g_hit.pwg : "(none)");
            /* g_hit is overwritten by the next probe. Keep the URI of
             * the first printer that matches the color mode. */
            if (iw_ipp_pick_printer(kinds, i + 1, wantColor) == i &&
                strlen(g_hit.uri) < sizeof line)
                snprintf(line, sizeof line, "%s", g_hit.uri);
        }
        chosen = iw_ipp_pick_printer(kinds, listed, wantColor);
        if (chosen < 0 || line[0] == '\0' || strlen(line) >= uriCap) {
            append_msg(out, outCap, nmsg,
                       "\nno %s printer; ipp discover <n> chooses one",
                       wantColor ? "color" : "gray-only");
            return false;
        }
        snprintf(uri, uriCap, "%s", line);
        append_msg(out, outCap, nmsg, "\nsaved %d\n%s", chosen + 1, line);
        return true;
    }
}

/* `ipp find <ipv4>`: try the usual queue paths on port 631. The first
 * HTTP 2xx wins. A 426 retries that same path over TLS. The saved URI
 * is a printer-uri-supported value whose path is the print queue, or
 * the path that answered when the attribute is missing. */
bool console_find(void *, const char *ip, char *uri, size_t uriCap,
                  char *out, size_t outCap) {
    int n;
    if (!iw_lwip_net_ready()) {
        snprintf(out, outCap, "find: net down (%s)",
                 g_netState == NET_CONNECTING ? "joining"
                 : g_netState == NET_LINKED   ? "no ip"
                                              : "off");
        return false;
    }
    if (g_band.streamActive() || g_jobs.ringPending()) {
        snprintf(out, outCap, "find: busy (job in flight)");
        return false;
    }
    /* A kept-alive TLS session holds the RAM the probe handshake needs. */
    g_jobs.release();
    if (!ipp_find_at(ip, 0, out, outCap))
        return false;
    if (strlen(g_hit.uri) >= uriCap) {
        snprintf(out, outCap, "find: queue URI at %s does not fit", ip);
        return false;
    }
    snprintf(uri, uriCap, "%s", g_hit.uri);
    n = snprintf(out, outCap, "find: %s\n%s",
                 g_hit.model[0] ? g_hit.model : "(unknown model)", g_hit.uri);
    if (n < 0)
        n = 0;
    if (g_hit.formats[0] && (size_t)n < outCap)
        n += snprintf(out + n, outCap - (size_t)n, "\nformats: %s",
                      g_hit.formats);
    if (g_hit.pwg[0] && n > 0 && (size_t)n < outCap)
        snprintf(out + n, outCap - (size_t)n, "\npwg: %s", g_hit.pwg);
    return true;
}

/* Persist the queue chosen by an automatic browse. full=false matches
 * a console `ipp` commit: the job stream rebinds, the radio stays up. */
static bool commit_printer(const char *uri) {
    iw_cfg before = g_cfg;
    if (!uri || !uri[0] || strlen(uri) >= sizeof g_cfg.ipp_uri) {
        printf("discover: printer URI does not fit\r\n");
        return false;
    }
    snprintf(g_cfg.ipp_uri, sizeof g_cfg.ipp_uri, "%s", uri);
    if (!iw_cfg_save(iw_flash_store(), &g_cfg)) {
        g_cfg = before;
        printf("discover: save failed\r\n");
        return false;
    }
    g_uriWasSet = 1;
    reinit_dev(false);
    printf("ok\r\n");
    return true;
}

void discover_autostart(void) {
    static char uri[128];
    static char report[512];
    if (g_cfg.ipp_uri[0]) {
        g_uriWasSet = 1;
        g_discAuto = DISC_DONE;
        return;
    }
    if (g_uriWasSet) {
        /* `ipp clear` while the link is up: look again. */
        g_uriWasSet = 0;
        g_discAuto = DISC_IDLE;
    }
    if (g_discAuto == DISC_DONE)
        return;
    if (g_discAuto == DISC_IDLE) {
        g_discAuto = DISC_WAIT;
        g_discAutoAt = make_timeout_time_ms(3000);
        return;
    }
    if (!time_reached(g_discAutoAt))
        return;
    if (g_band.streamActive() || g_jobs.ringPending())
        return;
    g_discAuto = DISC_DONE;
    uri[0] = '\0';
    report[0] = '\0';
    if (console_discover(nullptr, "", uri, sizeof uri, report, sizeof report)) {
        if (report[0])
            console_puts(nullptr, report);
        commit_printer(uri);
    } else if (report[0]) {
        console_puts(nullptr, report);
    }
}

bool console_probe(void *, char *out, size_t cap) {
    if (!iw_lwip_net_ready()) {
        snprintf(out, cap, "test: net down (%s)",
                 g_netState == NET_CONNECTING ? "joining"
                 : g_netState == NET_LINKED   ? "no ip"
                                              : "off");
        return false;
    }
    char host[64], path[96], uri[192];
    uint16_t port = 631;
    if (iw_uri_split(g_cfg.ipp_uri, host, sizeof host, &port, path,
                     sizeof path) != IW_OK) {
        snprintf(out, cap, "test: bad ipp uri '%s'", g_cfg.ipp_uri);
        return false;
    }
    /* A kept-alive TLS session on the job slot would hold ~40 KB of RAM
     * the second handshake needs; drop it when no page is in flight. */
    if (!g_band.streamActive() && g_jobs.ringPending() == 0)
        g_jobs.release();
    iw_transport *t = iw_lwip_acquire();
    if (!t) {
        snprintf(out, cap, "test: both transports busy");
        return false;
    }
    bool wantTls = g_jobs.tls();
    probe_uri(uri, sizeof uri, wantTls, host, port, path);
    ProbeOut o;
    ipp_probe(t, wantTls, host, port, path, uri, &o);
    const char *mode = wantTls ? "ipps" : "ipp";
    bool ok = false;
    if (o.step == PS_REPLY && o.r.status == 426 && !wantTls) {
        /* "Upgrade Required: TLS": retry the way the job stream will. */
        probe_uri(uri, sizeof uri, true, host, port, path);
        ProbeOut o2;
        ipp_probe(t, true, host, port, path, uri, &o2);
        if (o2.step == PS_REPLY) {
            g_jobs.setTls(true);
            g_tlsProbed = true;
            snprintf(out, cap,
                     "test: %s:%u plain ipp -> 426 (needs TLS); ipps -> http "
                     "%u (%d ms)%s; printing will use ipps",
                     host, (unsigned)port, (unsigned)o2.r.status, o2.ms,
                     o2.r.ok ? "" : " [non-2xx]");
            ok = o2.r.ok;
        } else {
            snprintf(out, cap,
                     "test: %s:%u plain ipp -> 426 (needs TLS); ipps connect "
                     "failed (%d, %d ms)",
                     host, (unsigned)port, (int)o2.connectErr, o2.ms);
        }
    } else if (o.step == PS_CONNECT_FAIL) {
        snprintf(out, cap, "test: connect %s:%u (%s) failed (%d, %d ms)",
                 host, (unsigned)port, mode, (int)o.connectErr, o.ms);
    } else if (o.step == PS_REPLY) {
        snprintf(out, cap, "test: %s:%u (%s) -> http %u (%d ms)%s", host,
                 (unsigned)port, mode, (unsigned)o.r.status, o.ms,
                 o.r.ok ? "" : " [non-2xx]");
        ok = o.r.ok;
    } else {
        snprintf(out, cap, "test: %s:%u (%s) -> %s (%d ms)", host,
                 (unsigned)port, mode,
                 o.bad ? "unparsable response" : "no/truncated response",
                 o.ms);
    }
    iw_lwip_release(t);
    return ok;
}

/* Print a canned self-test page through the normal pipeline. */
bool console_sample(void *, char *out, size_t cap) {
    if (g_jobs.ringPending() || g_band.streamActive()) {
        snprintf(out, cap, "sample: busy (job in flight)");
        return false;
    }
    if (g_rxActive) {
        snprintf(out, cap, "sample: Apple II page in progress");
        return false;
    }
    static const char *lines[] = {
        "iw-pico self-test\r\n",
        "01234567890123456789012345678901234567890123456789012345678901234"
        "567890123456789\r\n",
        "The quick brown fox jumps over the lazy dog.\r\n",
        "abcdefghijklmnopqrstuvwxyz !@#$%^&*()\r\n",
    };
    const uint8_t esc_at[2] = {0x1b, '@'};
    g_printer->write(esc_at, sizeof esc_at);
    for (const char *s : lines)
        g_printer->write((const uint8_t *)s, strlen(s));
    const uint8_t ff = 0x0c;
    g_printer->write(&ff, 1);
    g_printer->finish();
    g_band.finish();
    snprintf(out, cap, "sample: queued %d page(s) (%s)",
             g_band.pagesQueued(),
             iw_lwip_net_ready() ? "sending" : "held: net down");
    return true;
}

}  // namespace

int main() {
    stdio_init_all();
    stdio_set_translate_crlf(&stdio_usb, false);  // we emit \r\n ourselves
    watchdog_enable(2000, true);

    if (watchdog_hw->scratch[0] == kRebootMagic) {
        g_bootReason = "console reboot";
        watchdog_hw->scratch[0] = 0;
    } else if (watchdog_enable_caused_reboot()) {
        g_bootReason = "WATCHDOG (crash or hang)";
    }

    iw_cfg_load(iw_flash_store(), &g_cfg);

    g_net = iw_lwip_acquire();  // slot 0 for the job stream

    static ImageWriter printer(&g_band);
    g_printer = &printer;
    printer.setTrace(trace_event, nullptr);
    iw_lwip_set_wait_hook(wait_hook);

    /* Band ring sized for the configured page; slots shrink to fit RAM. */
    if (!reinit_dev(true))
        printf("!! running without band paper\n");

    iw_console &con = g_console;
    con.cfg = &g_cfg;
    con.flash = iw_flash_store();
    con.puts_msg = console_puts;
    con.print_ctx = nullptr;
    con.after_change = console_after_change;
    con.change_ctx = nullptr;
    con.status_extra = status_extra;
    con.status_ctx = nullptr;
    con.reboot = console_reboot;
    con.reboot_ctx = nullptr;
    con.probe = console_probe;
    con.probe_ctx = nullptr;
    con.find = console_find;
    con.find_ctx = nullptr;
    con.discover = console_discover;
    con.discover_ctx = nullptr;
    con.sample = console_sample;
    con.sample_ctx = nullptr;
    con.scan = console_scan;
    con.scan_ctx = nullptr;
    con.join = console_join;
    con.join_ctx = nullptr;
    con.trace = console_trace;
    con.trace_ctx = nullptr;

    a2pico_init(board);
    /* a2pico2.c's radio detect leaves the ADC mux on GPIO29 (WL_CLK).
     * Channel 4 is the temperature sensor, so the analog switch comes
     * off the SPI clock before cyw43 claims the pin. */
    adc_select_input(4);
    if (a2pico_led() >= 0) {  // not present on the Lite W
        gpio_init(a2pico_led());
        gpio_set_dir(a2pico_led(), GPIO_OUT);
    }
    gpio_init(kPinReset);  // already an input from a2pico; idempotent
    /* Off the Apple II bus this pin floats and the edge IRQ in a2pico2.c
     * storms.  A pull-up matches the slot's open-drain /RESET. */
    if (a2pico_radio())
        gpio_pull_up(kPinReset);

    printf("\r\nIW-pico build %u  %s  %s\r\n", (unsigned)IW_BUILD_NUM,
           IW_BUILD_DATE, IW_BUILD_GIT);
    printf("boot reason: %s\r\n", g_bootReason);
    printf("Apple II ImageWriter -> IPP (PWG). Type `help` on the USB console.\r\n");
    printf("band: %dx%dpx @%udpi %s, ring %d slots\r\n", g_band.widthPx(),
           g_band.heightPx(), g_band.dpi(), g_band.planes() > 1 ? "color" : "mono",
           g_band.ringSlots());
    if (g_cfg.ssid[0]) {
        net_start();
    } else {
        printf("net: no ssid configured (console: `ssid`... then `password`)\r\n");
        g_netRetry = make_timeout_time_ms(0);
    }

    int64_t last_us = time_us_64();
    for (;;) {
        watchdog_update();
        int64_t now = time_us_64();

        /* 1. Apple II bytes -> ImageWriter decoder (see pump_apple_fifo). */
        pump_apple_fifo(now);
        if (g_statusPageReq) {  // ESC ~ S from the Apple II
            g_statusPageReq = false;
            print_status_page();
            g_lastRxUs = now;  // full idle window from the trigger, not the last byte
        }

        /* 2. Reply bytes back to the Apple II (C009 reads, SSC style).
         * Never block: wready guards the shared FIFO. */
        while (multicore_fifo_wready()) {
            uint8_t b;
            if (!g_printer->takeReply(&b, 1))
                break;
            multicore_fifo_push_blocking(b);
        }

        /* 3. Idle flush: the Apple II's driver buffers to end-of-page; if
         * the byte stream goes quiet, close the page so it prints. */
        if (g_rxActive && g_cfg.idle_flush_s &&
            now - g_lastRxUs > (int64_t)g_cfg.idle_flush_s * 1000000) {
            g_rxActive = false;
            if (g_escSt) {
                /* ESC (~) borrowed for a trigger match: the stream ended,
                 * so it was real ink -- emit exactly what is pending. */
                static const uint8_t esc_tilde[2] = {0x1b, '~'};
                g_printer->write(esc_tilde, (size_t)g_escSt);
                g_escSt = 0;
            }
            g_printer->finish();
            g_band.finish();
            /* One sheet per IPP job: the next print starts at the top of
             * a fresh page, not where this one stopped. */
            g_printer->newPage();
        }

        /* 4. Stream closed pages out (non-blocking).  Gated on net so an
         * unconfigured radio cannot stall the loop; a page queued while
         * offline waits for the link (band drops pages if it overflows). */
        if ((g_band.streamActive() || g_band.streamable()) &&
            iw_lwip_net_ready()) {
            if (!g_band.streamActive())
                tls_autodetect(false); /* before a page's first byte, not mid-page */
            /* now arms the idle gate: the next page waits until the
             * printer has finished the one it just accepted. */
            g_jobs.page(&g_band, g_geom, nullptr, now);
        } else if (!g_tlsProbed && !g_rxActive && iw_lwip_net_ready()) {
            /* Idle: learn whether the printer wants TLS now, so the first
             * byte of a print does not pay for the probe. */
            tls_autodetect(true);
        }

        /* 5. Console + Apple II reset watch. */
        console_poll();
        check_a2_reset();

        /* 6. 1 Hz network tick. */
        if (now - last_us >= 1000000) {
            last_us = now;
            net_tick();
            sample_heap();
        }
    }
}
