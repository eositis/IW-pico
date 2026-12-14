# iw-pico — Apple II ImageWriter → network IPP printing

iw-pico turns an [a2pico](https://github.com/oliverschmidt/a2pico) (RP2350)
card in an Apple IIe/c+ into a **Super Serial Card configured as an
ImageWriter II** — except the "printer" is any IPP printer on your LAN.
Apple II software sends ordinary ImageWriter byte streams; the Pico
rasterizes them in real time, encodes **PWG/1.0 raster on the fly**
(chunked HTTP IPP `Print-Job`), and streams it to the printer. No
computer, no spool file, no PDF: paper comes out of the modern printer as
the Apple II prints it.

```
 Apple II  ──slot──▶  a2pico Lite W          LAN                IPP printer
 (Pr#7 /    6551 ACIA   core 1: SSC bus      ┌────┐   PWG/1.0   ┌───────────┐
  ImageWriter  ◀──backpressure── core 0:     │ Wi-├──srgb24/───▶│ e.g. IPP  │
  software)            ImageWriter engine →  │ Fi)│   bit/gray1 │ queue     │
                       rolling band window ──┘    └────────────▶└───────────┘
```

## What it does

- **Bus side (core 1):** a2pico's PIO bus (fetched from Oliver Schmidt's
  a2pico when the firmware is configured) plus the vendored Super Serial
  Card emulation — 6551 ACIA registers, the authentic SSC ROM
  (`341-0065-A.bin`), and slot I/O. Status follows the ACIA's TDRE, so
  when the Pico is busy the Apple II driver simply waits: flow control
  comes for free.
- **Raster (core 0):** the ImageWriter command decoder from
  [gs2print](https://github.com/jawaidbazyar2/gs2print) renders into a
  *band paper* — a rolling window of ~11 in of page with backfeed
  (rollback) support, so proportional spacing, superscripts and the
  ImageWriter graphics backfeed all work with zero page buffering.
- **Wire:** PWG/1.0 `Print-Job` over HTTP/1.1 chunked transfer, 2
  transport slots, produced strictly as a stream. Color is the default
  and composites the 4 CMYK ribbon planes to `srgb24`. `color mono`
  collapses every ribbon strike to black and sends 8-bit gray.
- **Config:** country code, DHCP or static IP, the IPP URI, page size,
  DPI, color mode, and tuning knobs live in a double-buffered, CRC'd
  journal in two flash sectors. The SSID and passphrase live in a2pico's
  shared Wi-Fi record. Every console change is saved, **everything
  survives a power cycle**. `factory` wipes both back to defaults.
- **Console:** a serial console over the Pico's USB port (USB-C, CDC
  ACM, 115200 8N1) to configure, test and diagnose everything.

## Hardware

| Board | Works? |
|---|---|
| **a2pico2 Lite W** (RP2350 + CYW43 radio) | ✔ the target board — PIO1 is free for the Wi-Fi chip |
| a2pico2 (40 pin, no radio) | ✖ firmware boots but printing needs the radio |

The card emulates the SSC in whichever slot it is plugged into; the
6502 bus interface decodes the slot-select lines. The emulated DIP
switches read 9600 baud, printer mode, and **80 columns** — deliberately
not 40, because in 40-column mode the Super Serial ROM echoes every
output byte to the Apple II's screen (graphics data would draw glyphs
and every `CHR$(7)` would ring the bell). With this card nothing you
print appears on the Apple II screen; output goes to the paper only.
Works in any slot of an IIe, IIc+, or IIgs. On the IIgs the ROM
enumerates as "your card", and Applesoft and ProDOS 8 print to it.
The card is not yet compatible with GS/OS. By default GS/OS only
supports an ImageWriter on the built-in serial ports.

## Build & flash

Requires the [Pico Pico SDK](https://github.com/raspberrypi/pico-sdk)
**2.3.0** and arm-none-eabi-gcc 13.

```sh
# firmware (UF2)
cmake -B build-firmware -G Ninja \
      -DPICO_SDK_PATH=$HOME/pico-sdk \
      -DPICO_BOARD=a2pico2 -DIW_PICO_FIRMWARE=ON
cmake --build build-firmware
# → build-firmware/iw-pico.uf2 : hold BOOTSEL, plug in USB, drop the file
# The journal sits in the two sectors under a2pico_flashsize(), which is
# the shared Wi-Fi record. The program text is about 700 KB, so it also
# fits the RP2354B.

# host build: same engine + tests, no hardware needed
cmake -B build-host
ctest --test-dir build-host --output-on-failure
```

The host suite includes a full end-to-end test against a bundled
**mock IPP server** (`tests/mock_ipp.py`): real ImageWriter byte
streams → band paper → PWG → chunked HTTP → decoded back to pixels and
checked (mono and color scenarios, dead-server and half-dead-server
fault injection, 100-page soak).

Every firmware artifact stamps itself: `scripts/bump_build.cmake` runs
POST_BUILD — only after the elf/bin/hex/uf2 rules really re-ran — so
each successful link commits a fresh number into the tracked `BUILD_NUM`
counter and regenerates `build-firmware/gen/iw_build.h` with the
number, the UTC build date and the short git hash for the next one.
`BUILD_NUM` therefore always names the last artifact that really built;
no-op or interrupted builds burn nothing. The boot banner, `status` and
the Apple II `ESC ~ S` status page all carry the stamp, so any printed
sheet identifies the exact firmware that produced it. `ESC ~ P` opens
the control panel that is stored on the card; nothing extra has to be
copied onto a ProDOS disk. The counter is a
tracked file and changes on each firmware build — commit it together
with the work it was built from.

## Quickstart

1. Flash the UF2, keep the USB-C cable attached, open the Pico's serial
   port (115200). You get a banner:

   ```
   IW-pico build 10  2026-12-01 01:30Z  628210c
   boot reason: power-on
   Apple II ImageWriter -> IPP (PWG). Type `help` on the USB console.
   band: 2550x3300px @300dpi color, ring ... slots
   net: no ssid configured (console: `ssid`... then `password`)
   ```

   The build line tells you exactly which firmware is on the card; it
   is repeated by `status` and printed by the Apple II status page.

2. Point it at your network:

   ```
   ssid MyWifi
   password s3cret
   country DE
   ```

   - A few seconds after Wi-Fi is up, if no printer is saved, the card searches the LAN on its own.
   - One printer is saved automatically, using the encrypted queue when the printer offers one.
   - When several printers answer, it saves the first one that matches the color setting (color is the default).
   - If that is the wrong printer, run `ipp discover` and then `ipp discover <n>` to select the right one.
   - A guest network often blocks the search. `ipp find 192.168.1.50` probes port 631 and saves the queue the printer reports, so you do not have to know `/ipp/print`.
   - A URI can still be set by hand: `ipp ipp://192.168.1.50:631/ipp/print`.
   - The URI host may be an IP address or a hostname, for example `ipp://office-printer:631/ipp/print`.
   - If hostnames do not resolve, typically a static IP whose gateway is not a DNS resolver, point the card at one with `net dns <ipv4>`.
   - Watch for `net: up 192.168.1.123`.
   - `test` sends an IPP Get-Printer-Attributes probe and reports the HTTP status.
   - `sample` queues a canned self-test page through the real print pipeline.
   - If joining fails, the reason is printed. `scan` lists nearby 2.4 GHz networks so you can see what the radio actually hears.
   - If a program prints garbled output, run `trace on`, reproduce it from the Apple II, then `trace dump`. That prints what the program actually sent, plus live slot counters. `trace ssc` prints just the counters.

3. On the Apple II, select the card's slot as the printer (e.g. `Pr#7`
   from Applesoft, or the slot's printer driver) with any software that
   emits ImageWriter output. Text starts printing immediately; pages
   flush on form-feed or after `idle` seconds of silence.

Settings persist — after a power cycle the card rejoins Wi-Fi and prints
with no interaction.

## Configure from the Apple II

With the card in slot 1, at the Applesoft `]` prompt:

```basic
PR#1
PRINT CHR$(27);"~P"
```

That opens the control panel stored on the card. Nothing has to be
copied onto a ProDOS disk. The screen is 40 columns. `0` leaves the
panel and returns output to the Apple II screen.

The panel sets the same things as the USB console:

- **1 Network** — eight items: SSID, password, DHCP, static address,
  country, DNS, scan, and join.
- **2 Printer** — discover, find by IP, dpi, color or mono, letter or A4.
- **3 Diagnostics** — trace on, trace off, and view printer diagnostics.
- **4 Print sample page** — one canned page through the real print path.

The first screen's title row ends with `b` and the build number. Its
last line is `http://github.com/eositis/IW-pico`. After a discovery,
the diagnostic pages include the printer the card found. From **2
Printer** choose **1 Discover**. Then **3 Diagnostics**, **3 View
printer diagnostics**. Space or Return advances a page. `0` or `B`
goes back. `P` prints that report on the printer. `S` asks for an
email and posts the JSON to `https://iwprint.ositis.lv/report`. The
Wi-Fi passphrase is not in it. The USB console does the same with
`report email` and `report send`.

Full Apple II-side instructions, the complete console reference, and
troubleshooting: **[docs/apple2-guide.md](docs/apple2-guide.md)**.
First-boot bench checklist: **[docs/hil-checklist.md](docs/hil-checklist.md)**.

## Defaults

| Setting | Default | Console command |
|---|---|---|
| Wi-Fi | off (SSID unset) | `ssid` / `password` |
| Country | `US` | `country` |
| IP | DHCP | `net dhcp` / `net static ip gw mask` |
| DNS resolver | DHCP server (gateway when static) | `net dns <ipv4>` / `net dns clear` |
| IPP URI | unset | `ipp discover` / `ipp discover <n>`, `ipp find <ipv4>`, or `ipp ipp://host[:port][/path]` (port 631, path `/`; host = IP or hostname) |
| Page | US Letter | `page letter \| a4` |
| DPI | 300 (any value 72–1440; 300 is the network-printer standard) | `dpi` |
| Color | color | `color color` (default) / `color mono` (faster, black ink only) |
| Auto-LF after CR | on | `autolf on \| off` |
| Idle page flush | 8 s (0 = never) | `idle` |
| Backfeed window | auto | `rollback` |

## Repository layout

```
apple/      SSC ROM image + board glue for core 1
pico/       firmware main and the USB serial console
iwcore/     ImageWriter decoder + band paper (from gs2print, modified)
raster/     PWG/1.0 encoder (PackBits, color/mono)
net/        HTTP/IPP chunking, JobStream, lwIP transport
cfg/        flash journal for settings
docs/       user guide, hardware checklist, implementation plan
tests/      unit + end-to-end tests, mock IPP server
scripts/    e2e driver
```

## License

Firmware code: GPLv3 (derivative of gs2print). The a2pico bus library is
fetched at firmware configure time (MIT).
The vendored Apple Super Serial Card ROM is Apple's firmware; see
`apple/LICENSE.super-serial-card`.
