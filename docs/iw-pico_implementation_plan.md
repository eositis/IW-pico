IW‑Pico — Super Serial Card → ImageWriter emulation → PWG‑Raster → IPP on the A2Pico2Lite W

## Status (December 2026) — read before the design text below

Milestones 1–5 are **implemented** and running on the a2pico2 Lite W:
text and BeagleWrite-style graphics print through TLS to a real IPP
printer; settings, build stamp and diagnostics are live. The design
narrative below is kept as written; these assumptions it states are now
false:

* **Default dpi is 300, not 240** (§B, §H, §I): 300 is the de-facto
  network-printer standard; 72–1440 remains valid, `dpi 240` still
  selectable.
* **Print‑Job is chunked HTTP/1.1, not a pre‑known Content‑Length**
  (§E): the job opens at first ink and streams, so the total raster
  size is not known up front.
* **Color is the default, and there is no `pwgcolor` command** (§C,
  §H). `color color` sends srgb24; `color mono` sends 8‑bit gray and
  is the faster path. The design text's `pwgcolor` setting and the
  "Get‑Printer‑Attributes decides gray vs srgb" sketch are not in the
  console.
* **The IPPS‑on‑426 upgrade (§E) is implemented**: one small plain
  probe before the first page switches to direct TLS on the same port;
  `status` shows `tls on`, `test` reports both attempts.

Follow-on work (discovery, Apple II panel, diagnostics reporting) is
planned in [iw-pico-next-steps.md](iw-pico-next-steps.md).

Goal
Firmware for the A2Pico2Lite W (RP2350 + CYW43 Wi‑Fi) that:

Appears to the Apple II as a Super Serial Card in printer mode (same approach and unmodified SSC 6502 ROM firmware 341-0065-A.bin as oliverschmidt/super-serial-card).
Interprets the slot byte stream as ImageWriter II data using the gs2print core decoder (core/src/imagewriter.*, core/fonts/glyphs.*).
Instead of writing a PDF, streams PWG Raster on the fly over Wi‑Fi to an IPP printer (one IPP Print-Job per page).
Stores all settings (Wi‑Fi, IPP URI, page/dpi/color/auto‑LF, idle flush) in flash, surviving power cycles (and re‑flashing).
Success criteria
PR#n from Applesoft + PRINT produces a printed page on a real IPP printer; ESC ? probe is answered like an ImageWriter.
Draft/NLQ text, tabs, line spacing, CR/LF/auto‑LF, custom characters, graphics data sequences and multi‑page form‑feeds reproduce gs2print's raster (verified byte‑identical in a host test against the desktop core's own page bitmap at 720 dpi).
Faster‑than‑printer output never loses bytes: the Apple II is throttled via SSC status TXE/RDRF emulation.
Power cycle → Wi‑Fi reconnects, IPP target unchanged, status console shows same settings.
Full letter page of 80‑col text prints in seconds; RAM budget respected (see below); no core‑1 (Apple II bus) stalls caused by network latency.
Verified grounding (from cloned repos)
super‑serial-card (board.c, 163 lines): core‑1 slot emulation. Apple II→card bytes are pushed by core 1 into the shared SIO FIFO (sio_hw->fifo_wr); card→Apple II replies read from fifo_rd. Status read returns (fifo_st&3)<<3 → ACIA bits RDRF(3)/TDRE(4): if core 0 stops draining, the FIFO fills, TDRE clears, and the SSC 6502 ROM spin‑loops — the Apple II is flow‑controlled without any new mechanism. DIP SW1/SW2 are hard‑coded in ser_dipsw1/2_get() (we make them config‑driven).
a2pico lib: PICO_BOARD_HEADER_DIRS, RP2350 → a2pico2.c path (4 PIO SMs; the Lite W has the AND gate/ENBL that this path needs); already sets CYW43_PIO_CLOCK_DIV=3, anticipating CYW43 coexistence (RP2350 has 12 PIO SMs total; a2pico 4 + cyw43 2). boards/a2pico2.h confirms CYW43 on GP23/24/25/29 — free on the Lite W slot map, identical to the standard pico2_w module wiring → use stock board pico2_w, no custom board header. The firmware now builds as `a2pico2` (2 MB flash map) so the Wi-Fi credential sector matches Oliver Schmidt's other a2pico firmwares and the RP2354B.
gs2print core: gs2print.h C API (gs2_job_new/write/finish/take_reply/did_print) over ImageWriter (pure standard C++: <vector>, <unordered_map>, rare double/lround) painting 1440‑dpi grid rects through abstract Paper::ink(x,y,w,h,planes) / formFeed(); ink is emitted line‑wise from flushLine(), y grows monotonically except small backfeeds (ESC r/ESC J). Full‑page 4‑plane 720‑dpi bitmaps + libharu PDF in job.cpp/page.cpp are desktop‑only and get replaced; imagewriter.* + glyphs.* are vendored verbatim (glyphs are static const → flash). No zlib/haru needed.
No Pico SDK project exists for Wi‑Fi on these cards (a2retronet uses SLIP over USB, stores config on SD) → Wi‑Fi, IPP, and flash settings are new modules modeled on standard pico_cyw43_arch_lwip_threadsafe_background usage.
New repo layout (workspace IW-pico/)
Code block


CMakeLists.txt, pico_sdk_import.cmake     # Pico SDK ≥2.1, -DPICO_BOARD=pico2_w, C++20
third_party/a2pico/                       # FetchContent oliverschmidt/a2pico (as super-serial-card does)
apple/  board.c board.h main.c incbin.S 341-0065-A.bin   # from super-serial-card (adapted, see A)
iwcore/                                   # vendored from gs2print: imagewriter.{hpp,cpp}, glyphs.{hpp,cpp},
                                          # page.hpp (constants only), LICENSE-attribution notes
iwcore/bandpaper.cpp/.h                   # NEW embedded Paper: banded streaming rasterizer (replaces page.cpp/job.cpp)
raster/pwg.cpp/.h                         # NEW PWG 5102.4 FileHeader/PageHeader/rows encoder
net/ipp_client.c/.h  net/http_post.c/.h   # NEW minimal IPP-over-HTTP/1.1 client (lwIP raw API)
net/jobstream.c/.h                        # NEW page lifecycle → IPP job state machine
cfg/config.c/.h                           # NEW flash settings store
cfg/console.c                             # NEW USB CDC CLI
tests/native/                             # host test harness (see Testing)
docs/                                     # usage README (mirrors super-serial-card README style)
Implementation by subsystem
A. Apple II side (apple/) — keep the SSC device layer untouched in spirit
Copy board.c/board.h/incbin.S/341-0065-A.bin unchanged except: ser_dipsw1_get/ser_dipsw2_get return values computed from a RAM‑resident settings snapshot (auto‑LF bit SW1‑8, 80/40‑col bit in SW2, printer mode always). Settings snapshot is written by core 0 through a multicore_fifo‑free mailbox (single shared spin_locked struct in RAM).
Keep reset() hook; on asserted, also notify core 0 (flag) to finish/commit the in‑progress page (a Ctrl‑Reset mid‑print should still yield a page).
Core 0's main.c replaces the USB‑CDC bridge loop: each iteration drains the SIO FIFO (multicore_fifo_rvalid/pop) into the ImageWriter feed path only while the rasterizer accepts data (backpressure gate, §C), pushes take_reply bytes back only when the Apple II is polling (same wready pattern as original), and services the print job stream + console.
B. ImageWriter core port (iwcore/)
Vendor imagewriter.cpp/hpp, glyphs.cpp/hpp verbatim (diff‑friendly; note: gs2print ships no LICENSE — add attribution note and flag to user; web‑a2e glyph tables are MIT).
Provide the gs2_job C API subset (new/write/finish/take_reply/did_print/set_auto_lf) implemented on the new BandPaper so host tests and firmware share it. Drop PDF/ticket/preview APIs (job.cpp, page.cpp, libharu, zlib).
Heap: keep default newlib heap for decoder's vectors (tab list, custom chars); no allocation in per‑pixel paths (add reserve()s; rects are small POD vectors).
C. Banded streaming rasterizer (iwcore/bandpaper.cpp)
Implements Paper. Grid stays 1440 dpi; output pixel row = gridY / k with k = 1440/dpi (integer dpi choices: 120, 144, 160, 180, 240, 288, 360; default 240 mono, 180 color).
Ring of row‑planes (4 packed 1‑bit CMYK planes), row states: free → inked (inside rollback window) → committed → streamed → freed. ink() paints rects into rows inside the window; ink targeting rows older than the window is dropped and counted (dropped_ink counter surfaced on console/status). Rollback covers ESC r/ESC J nudge reprint: default window ≈ 1.6″ mono / 0.7″ color (defaults 384 mono rows / 128 color rows, RAM‑capped at boot).
Page lifecycle events emitted to jobstream: page_start(first ink), rows_committed(n), page_end(formFeed / feed past formH_ / finish / idle‑timeout / SSC reset). Blank pages never inked are dropped (matches did_print semantics).
feed() past formH_ naturally produces multiple pages → multiple IPP jobs; padding of the tail of each page (rows between last committed row and paper height) is done at page_end.
Mono output composites planes as "any plane" → gray1; color composites CMYK→sRGB (white‑background multiply, reuse of gs2_planes_composite logic per band).
Backpressure: when the ring has no free rows, the feed path stops consuming the SIO FIFO → Apple II blocked (§A).
D. PWG Raster encoder (raster/pwg.cpp)
Per page: PWG 5102.4 FileHeader(2048) + PageHeader(2048) + rows(BytesPerRow×Rows), ColorSpace Gray1 (mono default) or sRGB24 (color), HWResolution=dpi, Dimensions=full paper (Letter na_letter_8.5x11 default / A4 iso_a4_210x297mm), no ColorStatus entries. Bit order and black‑level conventions validated against Ghostscript's pwgraster decoder in host tests (gs decodes our golden files to expected PNGs).
E. IPP client + job stream (net/)
Hand‑rolled IPP/1.0 binary encoder/decoder (RFC 8011 subset): tags lang‑charset/naturalLanguage, uri, keyword, name, integer, boolean, no collections. Operations: Get‑Printer‑Attributes (probe: printer‑state, state‑reasons, document‑format‑supported, pwg-raster-document-type-supported) and Print‑Job (document-format=image/pwg-raster, compression=none, job-name, page-media, print-color-mode, sides=one-sided).
HTTP/1.1 POST over lwIP raw TCP: Content-Length known in advance because page geometry is fixed → header+IPP attrs sent at first ink, raster rows written as they commit, TCP sent callback releases ring rows. No chunked encoding, no Expect/100‑continue; response status parsed (successful-ok, job-id), job errors logged.
ipp://host[:port]/path parsed; DNS via lwIP dns_gethostbyname; default port 631. Plain ipp, plus TLS 1.2 client (mbedTLS via lwIP altcp) for printers that answer 426: auto-detected, or forced with an ipps:// URI; no certificate verification (self-signed printers).
Failure policy: connect fail → retry w/ backoff (30 s), page buffered in ring until window full then drop page (Apple II unblocks, error count + LED); mid‑job socket error → abort POST, drain remainder of that page, resume next page. pwgcolor auto: Get‑Printer‑Attributes result at boot decides gray1 vs srgb24 support warning.
Idle flush: idle <sec> config (default 8 s without bytes and with inked, unterminated page) → commit page.
F. Wi‑Fi (net + main)
pico_cyw43_arch_lwip_threadsafe_background; cyw43_set_country from config (default US); DHCP default, static IP optional fields; hostname iw-pico; reconnect loop with exponential backoff; CYW43 LED = network/job status.
G. Settings persistence (cfg/config.c)
Two 4 KiB sectors at fixed offsets 0x1FE000/0x1FF000 (below the 2 MB mark so they survive on 2 MB and 4 MB parts and survive UF2 reflash; our image stays well under). Record: magic 'IWPC', u16 version, u32 seq, payload, crc32 (RP2350 hardware CRC). Write‑through on every change (both sectors, seq++); boot picks newest valid; factory erases.
Schema: ssid[33], psk[65], country[3], static-ip flags (ip/gw/net), ipp_uri[128], page_size(u8), dpi(u16), color_mode(u8: mono/color), pwg_color(auto/gray1/srgb24), auto_lf(bool), idle_flush_s(u16), rollback_rows(u16). Saved snapshot mirrored to RAM for core‑1 DIP reads.
Writes go through flash_range_erase/program (SDK runs RAM‑resident, IRQs briefly off — only triggered from console/idle, never mid‑job).
H. Console + status (USB CDC, stdio_usb like super-serial-card)
Commands: help, status, ssid [x], password x, country x, ipp [uri], net dhcp|static ..., page letter|a4, dpi n, color mono|color, autolf on|off, idle s, wifi scan, test (probe printer + report), sample (render & print test page), factory, reboot. Each change auto‑saves. status = config, wifi link/IP, queue counters (rx/tx bytes, pages sent/failed, dropped‑ink).
Boot with no SSID configured: stay in console mode, slow LED blink. No host PC required for printing once configured.
Keep the super‑serial‑card README's “A2Pico USB Pwr off” warning.
Memory budget (RP2350 520 KB, static plan)
Item	Mono 240	Color 180
Ring rows (window+backlog)	~640×255 B ≈ 160 KB	~384×192×4 ≈ 295 KB → clamp to window 128+backlog 256 ≈ 289 KB, dpi auto‑reduced to 144 if needed
lwIP (custom lwipopts.h, TCP_SND_BUF ≈ 2×MSS)	~80 KB	~80 KB
USB CDC + stdio + stacks	~20 KB	20 KB
iwcore state (tabs, custom chars, scratch)	~16 KB	16 KB
Headroom	✔	tight — color mode auto‑reduces ring/dpi
Ring and TCP buffers sized at boot from color_mode/dpi with the clamp rule above; status reports the chosen sizes.

Edge cases (explicit behavior)
Split ESC sequences across FIFO drains → decoder already stateful; page finish() drops partial command (gs2print parity).
ESC ?/reply bytes → returned to Apple II via SIO FIFO (probe compatibility with GS Squared).
Page overflow (print past bottom) → new PWG page = new IPP job.
Printer rejects job (client‑error‑forbidden, e.g. bad queue) → surface status code on console/LED, keep accepting next page.
Wi‑Fi down while printing → ring fills → Apple II freezes at TXE (expected "slow printer" behavior); after 30 s failure budget pages drop so the Apple II always recovers.
Ctrl‑Reset mid page → SSC reset hook commits the page.
Concurrent console typing while printing → console runs from the same core‑0 loop; no reentrancy.
Testing
Host harness (tests/native/): CMake target compiling iwcore/, bandpaper, pwg, ipp_client (socket‑shimmed) natively.
Parity test: BandPaper at dpi 720 mono must reproduce gs2_job_page_bits() plane output of the desktop core byte‑for‑byte on fixtures (Applesoft text, tabs, ESC sequences from Imagewriter.md/PrinterEmulation.md, ESC J backfeed, graphics dump, multi‑page FF, custom chars).
PWG golden: decode committed output with Ghostscript (-sDEVICE=pnggray) → compare PNGs to reference renders; header field asserts.
Mock IPP server (Python): asserts IPP attr encoding (parseable by pyipp or manual decode), Content‑Length equals streamed bytes, response paths (ok / server‑error / socket kill) drive the documented failure policy; soak test streams 100 pages.
Firmware build: SDK 2.1, pico2_w, -Wall; check .map: core‑1 paths (board.c, a2pico2.c, firmware[]) RAM‑resident (grep symbols out of .flash); UF2 < 1 MB.
Hardware checklist (A2Pico2Lite W + real IPP printer + Apple II or KEGS‑style SSC slot harness): configure via console → test probe → PR#n text page → power‑cycle and re‑print with no reconfiguration → flood test (fast dump) shows throttle not loss → color sample on a color laser → factory recovery.
Milestones (implementation order)
Scaffold + vendored core; host harness with parity test green.
bandpaper + pwg encoder + mock‑IPP host e2e green.
Firmware bring‑up on Lite W: SSC path + FIFO parity with super‑serial‑card, console, config store + persistence.
Wi‑Fi + lwIP + real IPP print end‑to‑end on device.
Color mode, backpressure/robustness hardening, docs + Apple II‑side usage guide, HIL checklist.
Assumptions (flag now if wrong)
Target board = A2Pico2Lite W with a standard Raspberry Pi Pico 2 W module (CYW43 on GP23/24/25/29, AND‑gate/ENBL present) → stock pico2_w board file, Pico SDK ≥ 2.1.
gs2print has no LICENSE file: we vendor its core with attribution and you accept responsibility for upstream permission (will note in README + you may want to ping the author).
ipp:// on the LAN with automatic upgrade to IPPS/TLS when the printer demands it (426), one IPP job per spool page, default Letter/240 dpi/mono/gray1, auto‑LF default matching the current SSC DIP (auto‑LF on).
The Apple II side uses any ImageWriter‑targeted software (GS Squared, print utilities, Applesoft PR#) — this project emulates the printer device, not Apple II‑side drivers.

To do list:
Toolchain + environment check
Ground PWG/IPP wire formats from authoritative sources
M1: scaffold repo, vendor gs2print core + super-serial-card, git init
M1: native host harness + BandPaper parity test vs desktop Page
M2: pwg.cpp encoder + RLE + golden decode test (pure Python)
M2: mock IPP server e2e soak test
M3: firmware bring-up: SSC FIFO path, USB console, flash config store
M4: Wi-Fi + lwIP + real IPP print path
M5: color mode, backpressure hardening, docs, README


