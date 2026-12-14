# IW-Pico — Super Serial Card to ImageWriter emulation to PWG-Raster to IPP on the A2Pico2Lite W

## Status (December 2026)

Read this before the design text below. Milestones 1–5 are **implemented** and running on the a2pico2 Lite W: text and BeagleWrite-style graphics print through TLS to a real IPP printer. Settings, the build stamp, and diagnostics are live.

Discovery (`ipp find`, `ipp discover`), the Apple II control panel, and the diagnostic report are implemented. Their record is [iw-pico-next-steps.md](iw-pico-next-steps.md). Modem mode is not built.

The design narrative below is the original plan, reformatted into sections. These assumptions it states are now false:

* **Default dpi is 300, not 240** (§B, §H, §I): 300 is the de-facto network-printer standard; 72–1440 remains valid, and `dpi 240` is still selectable.
* **Print-Job is chunked HTTP/1.1, not a pre-known Content-Length** (§E): the job opens at first ink and streams, so the total raster size is not known up front.
* **Color is the default, and there is no `pwgcolor` command** (§C, §H). `color color` sends srgb24; `color mono` sends 8-bit gray and is the faster path. The design text's `pwgcolor` setting and the "Get-Printer-Attributes decides gray vs srgb" sketch are not in the console.
* **The IPPS-on-426 upgrade (§E) is implemented**: one small plain probe before the first page switches to direct TLS on the same port. `status` shows `tls on`. `test` reports both attempts.

## Goal

Firmware for the A2Pico2Lite W (RP2350 + CYW43 Wi-Fi) that:

* Appears to the Apple II as a Super Serial Card in printer mode (same approach and unmodified SSC 6502 ROM firmware `341-0065-A.bin` as oliverschmidt/super-serial-card).
* Interprets the slot byte stream as ImageWriter II data using the gs2print core decoder (`core/src/imagewriter.*`, `core/fonts/glyphs.*`).
* Streams PWG Raster on the fly over Wi-Fi to an IPP printer (one IPP Print-Job per page), in place of writing a PDF.
* Stores all settings (Wi-Fi, IPP URI, page/dpi/color/auto-LF, idle flush) in flash, surviving power cycles and re-flashing.

## Success criteria

* `PR#n` from Applesoft plus `PRINT` produces a printed page on a real IPP printer. `ESC ?` is answered like an ImageWriter.
* Draft/NLQ text, tabs, line spacing, CR/LF/auto-LF, custom characters, graphics data sequences, and multi-page form-feeds reproduce gs2print's raster. Verified byte-identical in a host test against the desktop core's own page bitmap at 720 dpi.
* Faster-than-printer output never loses bytes. The Apple II is throttled via SSC status TXE/RDRF emulation.
* Power cycle, then Wi-Fi reconnects, the IPP target is unchanged, and the status console shows the same settings.
* A full letter page of 80-column text prints in seconds. The RAM budget below is respected. Network latency does not stall core 1 (the Apple II bus).

## Verified grounding

Checked against the cloned repos before this plan was written.

### super-serial-card

`board.c` is 163 lines and is the core-1 slot emulation. Apple II to card bytes are pushed by core 1 into the shared SIO FIFO (`sio_hw->fifo_wr`). Card to Apple II replies are read from `fifo_rd`.

A status read returns `(fifo_st&3)<<3`, which is the ACIA bits RDRF (3) and TDRE (4). If core 0 stops draining, the FIFO fills, TDRE clears, and the SSC 6502 ROM spin-loops. The Apple II is flow-controlled without any new mechanism.

DIP SW1 and SW2 are hard-coded in `ser_dipsw1_get` / `ser_dipsw2_get`. This plan makes them config-driven.

### a2pico

`PICO_BOARD_HEADER_DIRS` selects the RP2350 `a2pico2.c` path (4 PIO state machines). The Lite W has the AND gate / ENBL that this path needs. The library already sets `CYW43_PIO_CLOCK_DIV=3`, anticipating CYW43 coexistence. The RP2350 has 12 PIO state machines total: a2pico uses 4 and cyw43 uses 2.

`boards/a2pico2.h` puts CYW43 on GP23/24/25/29. Those pins are free on the Lite W slot map and match the standard pico2_w module wiring, so the firmware uses the stock `pico2_w` board file and no custom board header.

The firmware builds as `a2pico2` (2 MB flash map) so the Wi-Fi credential sector matches Oliver Schmidt's other a2pico firmwares and the RP2354B.

### gs2print

`gs2print.h` exposes a C API (`gs2_job_new` / `write` / `finish` / `take_reply` / `did_print`) over ImageWriter. The core is standard C++ (`<vector>`, `<unordered_map>`, rare `double` / `lround`). It paints 1440-dpi grid rects through abstract `Paper::ink(x,y,w,h,planes)` and `formFeed()`. Ink is emitted line-wise from `flushLine()`. `y` grows monotonically except for small backfeeds (`ESC r` / `ESC J`).

The full-page 4-plane 720-dpi bitmaps and libharu PDF in `job.cpp` / `page.cpp` are desktop-only and get replaced. `imagewriter.*` and `glyphs.*` are vendored verbatim. Glyphs are `static const`, so they live in flash. zlib and haru are not needed.

### Wi-Fi, IPP, and flash

No Pico SDK project exists for Wi-Fi on these cards. a2retronet uses SLIP over USB and stores config on SD. Wi-Fi, IPP, and flash settings are new modules, modeled on standard `pico_cyw43_arch_lwip_threadsafe_background` usage.

## Repository layout

Workspace `IW-pico/`:

```
CMakeLists.txt, pico_sdk_import.cmake     # Pico SDK >=2.1, -DPICO_BOARD=pico2_w, C++20
third_party/a2pico/                       # FetchContent oliverschmidt/a2pico (as super-serial-card does)
apple/  board.c board.h main.c incbin.S 341-0065-A.bin   # from super-serial-card (adapted, see A)
iwcore/                                   # vendored from gs2print: imagewriter.{hpp,cpp}, glyphs.{hpp,cpp},
                                          # page.hpp (constants only), LICENSE-attribution notes
iwcore/bandpaper.cpp/.h                   # NEW embedded Paper: banded streaming rasterizer (replaces page.cpp/job.cpp)
raster/pwg.cpp/.h                         # NEW PWG 5102.4 FileHeader/PageHeader/rows encoder
net/ipp_client.c/.h  net/http_post.c/.h   # NEW minimal IPP-over-HTTP/1.1 client (lwIP raw API)
net/jobstream.c/.h                        # NEW page lifecycle -> IPP job state machine
cfg/config.c/.h                           # NEW flash settings store
cfg/console.c                             # NEW USB CDC CLI
tests/native/                             # host test harness (see Testing)
docs/                                     # usage README (mirrors super-serial-card README style)
```

## Implementation by subsystem

### A. Apple II side (`apple/`)

Keep the SSC device layer untouched in spirit.

Copy `board.c`, `board.h`, `incbin.S`, and `341-0065-A.bin` unchanged except for the DIP getters. `ser_dipsw1_get` and `ser_dipsw2_get` return values computed from a RAM-resident settings snapshot (auto-LF bit SW1-8, 80/40-col bit in SW2, printer mode always). Core 0 writes that snapshot through a `multicore_fifo`-free mailbox: a single shared spin-locked struct in RAM.

Keep the `reset()` hook. When reset is asserted, also notify core 0 (a flag) to finish and commit the in-progress page. A Ctrl-Reset mid-print should still yield a page.

Core 0's `main.c` replaces the USB-CDC bridge loop. Each iteration:

* Drains the SIO FIFO (`multicore_fifo_rvalid` / `pop`) into the ImageWriter feed path only while the rasterizer accepts data (backpressure gate, §C).
* Pushes `take_reply` bytes back only when the Apple II is polling (same `wready` pattern as the original).
* Services the print job stream and the console.

### B. ImageWriter core port (`iwcore/`)

Vendor `imagewriter.cpp` / `.hpp` and `glyphs.cpp` / `.hpp` verbatim so diffs stay readable. gs2print ships no LICENSE. Add an attribution note and flag that to the user. The web-a2e glyph tables are MIT.

Provide the `gs2_job` C API subset (`new` / `write` / `finish` / `take_reply` / `did_print` / `set_auto_lf`) on the new BandPaper, so host tests and firmware share it. Drop the PDF, ticket, and preview APIs (`job.cpp`, `page.cpp`, libharu, zlib).

Keep the default newlib heap for the decoder's vectors (tab list, custom characters). No allocation in per-pixel paths. Add `reserve()` calls. Rects are small POD vectors.

### C. Banded streaming rasterizer (`iwcore/bandpaper.cpp`)

Implements `Paper`. The grid stays 1440 dpi. An output pixel row is `gridY / k` with `k = 1440/dpi`. Integer dpi choices: 120, 144, 160, 180, 240, 288, 360. The plan's default is 240 mono and 180 color. See the status block: the firmware default is now 300.

The ring holds row-planes (4 packed 1-bit CMYK planes). Row states are free, then inked (inside the rollback window), then committed, then streamed, then freed. `ink()` paints rects into rows inside the window. Ink aimed at rows older than the window is dropped and counted (`dropped_ink`, shown on the console and in `status`).

Rollback covers the `ESC r` / `ESC J` nudge reprint. The default window is about 1.6 inches mono or 0.7 inches color (384 mono rows / 128 color rows, RAM-capped at boot).

Page lifecycle events go to jobstream: `page_start` (first ink), `rows_committed(n)`, and `page_end` (formFeed, feed past `formH_`, finish, idle timeout, or SSC reset). Blank pages that were never inked are dropped, matching `did_print`.

`feed()` past `formH_` produces multiple pages, and therefore multiple IPP jobs. Padding of the tail of each page (rows between the last committed row and the paper height) happens at `page_end`.

Mono output composites planes as "any plane" into gray1. Color composites CMYK to sRGB (white-background multiply, reusing `gs2_planes_composite` per band).

Backpressure: when the ring has no free rows, the feed path stops consuming the SIO FIFO, and the Apple II blocks (§A).

### D. PWG Raster encoder (`raster/pwg.cpp`)

Each page is a PWG 5102.4 `FileHeader` (2048) plus a `PageHeader` (2048) plus rows (`BytesPerRow` times `Rows`).

* ColorSpace is Gray1 (the plan's mono default) or sRGB24 (color).
* `HWResolution` is the dpi.
* Dimensions are the full paper size. Letter `na_letter_8.5x11` is the default. A4 is `iso_a4_210x297mm`.
* No ColorStatus entries.

Bit order and black-level conventions are validated against Ghostscript's pwgraster decoder in host tests. Ghostscript decodes the golden files to the expected PNGs.

### E. IPP client and job stream (`net/`)

Hand-rolled IPP/1.0 binary encoder and decoder (RFC 8011 subset). Tags: lang-charset, naturalLanguage, uri, keyword, name, integer, boolean. No collections.

Operations:

* Get-Printer-Attributes. The probe reads printer-state, state-reasons, document-format-supported, and pwg-raster-document-type-supported.
* Print-Job. Attributes are `document-format=image/pwg-raster`, `compression=none`, job-name, page-media, print-color-mode, and `sides=one-sided`.

HTTP/1.1 POST over lwIP raw TCP. The plan assumed Content-Length is known in advance because page geometry is fixed: the header and IPP attributes go out at first ink, raster rows are written as they commit, and the TCP sent callback releases ring rows. No chunked encoding and no Expect/100-continue in that sketch. The response status is parsed (`successful-ok`, job-id) and job errors are logged. See the status block: the firmware streams with chunked encoding because the raster size is not known up front.

`ipp://host[:port]/path` is parsed. DNS uses lwIP `dns_gethostbyname`. The default port is 631. Plain `ipp://` is supported, plus a TLS 1.2 client (mbedTLS via lwIP altcp) for printers that answer 426. That upgrade is auto-detected, or forced with an `ipps://` URI. Certificates are not verified, because printers are self-signed.

Failure policy:

* Connect failure retries with backoff (30 s). The page stays buffered in the ring until the window is full, then the page is dropped. The Apple II unblocks. The error count increments and the LED reflects it.
* A mid-job socket error aborts the POST, drains the remainder of that page, and resumes on the next page.
* The plan's `pwgcolor auto` used the Get-Printer-Attributes result at boot to decide gray1 versus srgb24 and to warn about support. That command is not in the firmware. See the status block.

Idle flush: `idle <sec>` (default 8 s with no bytes, and with an inked, unterminated page) commits the page.

### F. Wi-Fi

`pico_cyw43_arch_lwip_threadsafe_background`. `cyw43_set_country` comes from config (default US). DHCP is the default. Static IP is optional. Hostname is `iw-pico`. Reconnect uses exponential backoff. The CYW43 LED shows network and job status.

### G. Settings persistence (`cfg/config.c`)

Two 4 KiB sectors at fixed offsets `0x1FE000` and `0x1FF000`, below the 2 MB mark, so they survive on 2 MB and 4 MB parts and survive a UF2 reflash. The image stays well under that mark.

The record is magic `IWPC`, a `u16` version, a `u32` seq, the payload, and a crc32 (RP2350 hardware CRC). Every change writes through both sectors and increments seq. Boot picks the newest valid record. Factory erases them.

Schema: `ssid[33]`, `psk[65]`, `country[3]`, static-ip flags (ip/gw/net), `ipp_uri[128]`, `page_size` (`u8`), `dpi` (`u16`), `color_mode` (`u8`: mono/color), `pwg_color` (auto/gray1/srgb24), `auto_lf` (bool), `idle_flush_s` (`u16`), `rollback_rows` (`u16`). The saved snapshot is mirrored to RAM for core-1 DIP reads.

Writes go through `flash_range_erase` / `flash_range_program`. The SDK runs that code from RAM with IRQs briefly off. Writes happen from the console or while idle, never mid-job.

### H. Console and status

USB CDC, `stdio_usb`, in the style of super-serial-card.

Commands: `help`, `status`, `ssid [x]`, `password x`, `country x`, `ipp [uri]`, `net dhcp|static ...`, `page letter|a4`, `dpi n`, `color mono|color`, `autolf on|off`, `idle s`, `wifi scan`, `test` (probe the printer and report), `sample` (render and print a test page), `factory`, `reboot`. Each change auto-saves.

`status` shows the config, the Wi-Fi link and IP, and queue counters (rx/tx bytes, pages sent and failed, dropped ink).

Boot with no SSID configured stays in console mode with a slow LED blink. Once configured, no host PC is required for printing.

Keep the super-serial-card README's "A2Pico USB Pwr off" warning.

## Memory budget

RP2350 has 520 KB. This is the static plan from the original design (240 dpi mono, 180 dpi color).

| Item | Mono 240 | Color 180 |
|---|---|---|
| Ring rows (window + backlog) | ~640 x 255 B, about 160 KB | ~384 x 192 x 4, about 295 KB |
| lwIP (`lwipopts.h`, `TCP_SND_BUF` about 2 x MSS) | ~80 KB | ~80 KB |
| USB CDC + stdio + stacks | ~20 KB | 20 KB |
| iwcore state (tabs, custom chars, scratch) | ~16 KB | 16 KB |
| Headroom | Comfortable | Tight |

Color mode clamps the ring to a window of 128 plus a backlog of 256, about 289 KB, and auto-reduces dpi to 144 if needed.

The ring and TCP buffers are sized at boot from `color_mode` and dpi, using that clamp. `status` reports the chosen sizes.

## Edge cases

* Split ESC sequences across FIFO drains stay inside the decoder, which is already stateful. `finish()` drops a partial command, matching gs2print.
* `ESC ?` reply bytes go back to the Apple II through the SIO FIFO, so GS Squared's probe still works.
* Printing past the bottom of the page starts a new PWG page, which is a new IPP job.
* A rejected job (`client-error-forbidden`, for example a bad queue) surfaces the status code on the console and the LED. The card keeps accepting the next page.
* Wi-Fi down while printing fills the ring. The Apple II freezes at TXE, the same behavior as a slow printer. After a 30 s failure budget, pages drop so the Apple II always recovers.
* Ctrl-Reset mid-page: the SSC reset hook commits the page.
* Console typing while printing stays on the same core-0 loop. There is no reentrancy.

## Testing

Host harness (`tests/native/`): a CMake target that compiles `iwcore/`, bandpaper, pwg, and `ipp_client` (socket-shimmed) natively.

Parity: BandPaper at 720 dpi mono must reproduce `gs2_job_page_bits()` plane output of the desktop core byte for byte. Fixtures cover Applesoft text, tabs, ESC sequences from `Imagewriter.md` and `PrinterEmulation.md`, `ESC J` backfeed, a graphics dump, multi-page form-feed, and custom characters.

PWG golden files: decode the committed output with Ghostscript (`-sDEVICE=pnggray`) and compare the PNGs to reference renders. Assert the header fields.

Mock IPP server (Python): the IPP attribute encoding must be parseable by pyipp or by a manual decode. Content-Length equals the streamed bytes. Response paths (ok, server-error, socket kill) drive the failure policy above. A soak test streams 100 pages.

Firmware build: SDK 2.1, `pico2_w`, `-Wall`. Check the `.map`: core-1 paths (`board.c`, `a2pico2.c`, `firmware[]`) are RAM-resident (those symbols are not in flash). The UF2 is under 1 MB.

Hardware checklist, on an A2Pico2Lite W with a real IPP printer and an Apple II or a KEGS-style SSC slot harness:

1. Configure from the console.
2. Run the test probe.
3. Print a `PR#n` text page.
4. Power-cycle and print again with no reconfiguration.
5. Flood test (a fast dump) shows throttle, and no lost bytes.
6. Print a color sample on a color laser.
7. Confirm factory recovery.

## Milestones

1. Scaffold and vendored core. Host harness with the parity test green.
2. bandpaper, the PWG encoder, and the mock-IPP host end-to-end test green.
3. Firmware bring-up on the Lite W: SSC path and FIFO parity with super-serial-card, console, config store, and persistence.
4. Wi-Fi, lwIP, and a real IPP print end to end on the device.
5. Color mode, backpressure and robustness hardening, docs, the Apple II usage guide, and the HIL checklist.

## Assumptions

Flag these if they turn out wrong. The status block records which ones already did.

* Target board is an A2Pico2Lite W with a standard Raspberry Pi Pico 2 W module (CYW43 on GP23/24/25/29, AND-gate/ENBL present). That means the stock `pico2_w` board file and Pico SDK 2.1 or newer.
* gs2print has no LICENSE file. The core is vendored with attribution, and the project owner accepts responsibility for upstream permission. Note that in the README. Consider pinging the author.
* `ipp://` on the LAN, with an automatic upgrade to IPPS/TLS when the printer demands it (426). One IPP job per spool page. The plan's defaults were Letter, 240 dpi, mono, gray1, and auto-LF on, matching the SSC DIP this plan started from.
* The Apple II side uses any ImageWriter-targeted software (GS Squared, print utilities, Applesoft `PR#`). This project emulates the printer device, not Apple II-side drivers.

## To do

- [ ] Toolchain and environment check
- [ ] Ground PWG/IPP wire formats from authoritative sources
- [ ] M1: scaffold the repo, vendor the gs2print core and super-serial-card, `git init`
- [ ] M1: native host harness and BandPaper parity test against the desktop Page
- [ ] M2: `pwg.cpp` encoder, RLE, and a golden decode test (pure Python)
- [ ] M2: mock IPP server end-to-end soak test
- [ ] M3: firmware bring-up (SSC FIFO path, USB console, flash config store)
- [ ] M4: Wi-Fi, lwIP, and the real IPP print path
- [ ] M5: color mode, backpressure hardening, docs, README
