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
#include <string.h>

#include "hardware/gpio.h"
#include "hardware/watchdog.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "pico/time.h"

extern "C" {
#include "a2pico.h"
#include "apple/board.h"
#include "cfg/cfg.h"
#include "pico/console.h"
#include "pico/flash_store.h"
}

#include "iwcore/bandpaper.hpp"
#include "iwcore/imagewriter.hpp"
#include "net/jobstream.h"
#include "net/transport.h"

namespace {

/* ---------------- static arenas (no heap beyond STL's small uses) ------ */
alignas(8) uint8_t g_bandArena[224 * 1024];
alignas(4) uint8_t g_jsRing[16 * 1024];
alignas(4) uint8_t g_jsScratch[8 * 1024];

/* ---------------- device state ------------------------------------------ */
iw_cfg g_cfg;
BandPaper g_band;
ImageWriter *g_printer = nullptr;           // allocated from tiny heap once
JobStream g_jobs;
pwg::PageGeom g_geom;
uint32_t g_rxBytes = 0;
bool g_rxActive = false;                    // bytes since last flush check
int64_t g_lastRxUs = 0;

/* ---------------- M3 stub transport -------------------------------------
 * M4 replaces this with an lwIP-bound iw_transport.  For now every connect
 * fails with IW_ECONN: pages drain and drop, and nothing on the Apple II
 * side can wedge.                                                   */
iw_err stub_connect(iw_transport *, const char *, uint16_t) { return IW_ECONN; }
size_t stub_space(iw_transport *) { return 0; }
iw_err stub_write(iw_transport *, const uint8_t *, size_t) { return IW_ECONN; }
int stub_read(iw_transport *, uint8_t *, size_t) { return IW_ECONN; }
void stub_close(iw_transport *) {}
iw_transport g_stub = {nullptr, stub_connect, stub_space, stub_write,
                       stub_read, stub_close};

/* ---------------- geometry ---------------------------------------------- */
pwg::PageGeom make_geom(const BandPaper &band, const iw_cfg &cfg) {
    pwg::PageGeom g{};
    g.dpi = band.dpi();
    g.widthPx = band.widthPx();
    g.heightPx = band.heightPx();
    g.color = cfg.pwg_color == 2 && cfg.color_mode;  // M5 wires srgb24
    if (cfg.page_size == BandPaper::PAGE_A4) {
        g.widthPt = 595;
        g.heightPt = 842;
        g.mediaName = "iso_a4_210x297mm";
    } else {
        g.widthPt = 612;
        g.heightPt = 792;
        g.mediaName = "na_letter_8.5x11";
    }
    return g;
}

/* Bring band/printer/jobstream in line with g_cfg. */
bool reinit_dev(bool full) {
    if (full) {
        BandPaper::Params p;
        p.dpi = g_cfg.dpi;
        p.size = g_cfg.page_size ? BandPaper::PAGE_A4 : BandPaper::PAGE_LETTER;
        p.color = g_cfg.color_mode != 0;
        p.rollback = g_cfg.rollback_rows ? g_cfg.rollback_rows : 384;
        bool ok = false;
        for (int slots : {768, 512, 384, 256}) {
            p.ringSlots = slots;
            if (BandPaper::validParams(p) &&
                BandPaper::arenaBytes(p) <= sizeof g_bandArena &&
                g_band.init(p, g_bandArena, sizeof g_bandArena)) {
                ok = true;
                break;
            }
        }
        if (!ok) {
            printf("!! band paper init failed (dpi=%u color=%s)\n", g_cfg.dpi,
                   g_cfg.color_mode ? "color" : "mono");
            return false;
        }
        g_geom = make_geom(g_band, g_cfg);
    }
    g_printer->setAutoLineFeed(g_cfg.auto_lf != 0);
    if (!g_jobs.begin(&g_stub, g_cfg.ipp_uri, g_jsRing, sizeof g_jsRing,
                      g_jsScratch, sizeof g_jsScratch))
        printf("!! bad ipp uri '%s' (printing disabled)\n", g_cfg.ipp_uri);
    return true;
}

/* ---------------- console bindings --------------------------------------- */
void console_puts(void *, const char *msg) {
    printf("%s\r\n", msg);
}

void console_after_change(void *, bool full) {
    reinit_dev(full);
}

void console_reboot(void *) {
    watchdog_enable(50, true);
    for (;;)
        ;
}

void status_extra(void *, char *out, size_t cap) {
    uint64_t up = time_us_64() / 1000000ull;
    snprintf(out, cap,
             "up %llus  rx %lu  band live %d  queued %d  drop p%lu/i%lu\r\n"
             "net stub (M4)  sent %u  failed %u  last http %u  ring %d",
             (unsigned long long)up, (unsigned long)g_rxBytes,
             g_band.liveRows(), g_band.pagesQueued(),
             (unsigned long)g_band.droppedPages(),
             (unsigned long)g_band.droppedInkRows(),
             (unsigned)g_jobs.pagesSent(), (unsigned)g_jobs.pagesFailed(),
             (unsigned)g_jobs.lastStatus(), (int)g_jobs.ringPending());
}

iw_console g_console;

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
        uint8_t b;
        while (g_printer->takeReply(&b, 1))
            ;
    }
    was_asserted = asserted;
}

}  // namespace

int main() {
    stdio_init_all();
    stdio_set_translate_crlf(&stdio_usb, false);  // we emit \r\n ourselves
    watchdog_enable(2000, true);

    iw_cfg_load(iw_flash_store(), &g_cfg);

    static ImageWriter printer(&g_band);
    g_printer = &printer;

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

    a2pico_init(board);
    if (a2pico_led() >= 0) {  // not present on the Lite W
        gpio_init(a2pico_led());
        gpio_set_dir(a2pico_led(), GPIO_OUT);
    }
    gpio_init(kPinReset);  // already an input from a2pico; idempotent

    printf("\r\niw-pico: Apple II ImageWriter -> IPP (PWG). Type `help`.\r\n");
    printf("band: %dx%dpx @%udpi %s, ring %d slots\r\n", g_band.widthPx(),
           g_band.heightPx(), g_band.dpi(), g_band.planes() > 1 ? "color" : "mono",
           g_band.ringSlots());

    int64_t last_us = time_us_64();
    for (;;) {
        watchdog_update();
        int64_t now = time_us_64();

        /* 1. Apple II bytes -> ImageWriter decoder.  Stop draining when the
         * band ring fills: TDRE then clears in ser_status and the Apple II
         * driver waits, which is the whole backpressure story.
         * burstRows=64: worst case inked by one already-buffered chunk
         * (a 24-proportional-char graphics line at 1/6" ~ 40 rows). */
        int got = 0;
        while (got < 64 && multicore_fifo_rvalid() &&
               !g_band.backpressured(64)) {
            uint8_t b = (uint8_t)multicore_fifo_pop_blocking();
            g_printer->write(&b, 1);
            g_rxBytes++;
            got++;
        }
        if (got) {
            g_rxActive = true;
            g_lastRxUs = now;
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
            g_printer->finish();
            g_band.finish();
        }

        /* 4. Stream closed pages out (non-blocking). */
        if (g_band.streamActive() || g_band.pagesQueued())
            g_jobs.page(&g_band, g_geom);

        /* 5. Console + Apple II reset watch. */
        console_poll();
        check_a2_reset();

        if (now - last_us > 1000000)
            last_us = now;  // hook for M4's 1 Hz network tick
    }
}
