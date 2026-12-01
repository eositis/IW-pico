# iw-pico — hardware-in-the-loop checklist

First-boot bench procedure. Work top to bottom; each step states what
to see. Stop at the first mismatch and check the troubleshooting
table at the end.

## 0. Prerequisites

- [ ] **a2pico2 Lite W** board (RP2350, CYW43 radio — a board *without*
      the W cannot print, there is no network)
- [ ] USB-C **data** cable; a host running `picotool` (or just a file
      manager in BOOTSEL mode)
- [ ] 2.4 GHz WPA2-PSK Wi-Fi with known SSID/PSK and country code
- [ ] An IPP-reachable printer or CUPS queue on that network
      (`ipconfig`/`ping` it from a laptop first; CUPS: sharing on,
      `cupsd.conf` `BrowseAddress`/`Port 631` default is fine)
- [ ] Apple IIe / IIc+ / IIGS (unmodified), known-good slot (on the
      IIGS the slot ROM enumerates as "your card")

## 1. Build + flash

```
cmake -B build-firmware -G Ninja -DPICO_SDK_PATH=$HOME/pico-sdk \
      -DPICO_BOARD=pico2_w -DIW_PICO_FIRMWARE=ON
cmake --build build-firmware
```

- [ ] `build-firmware/iw-pico.uf2` exists;
      `picotool info` shows family `rp2350-arm-s`, name `iw-pico`
- [ ] Build stamp committed (cmake prints `iw-pico build N @ ... committed;
      N+1 prepared`); `BUILD_NUM` == N and matches this uf2's embedded
      stamp; `build-firmware/gen/iw_build.h` exists — commit `BUILD_NUM`
      with the work it was built from
- [ ] BOOTSEL (hold button → plug USB) → copy UF2 → board reboots
- [ ] `arm-none-eabi-size iw-pico.elf` sanity: text ≈ 642 K, bss ≈ 413 K

## 2. Console bring-up (no Apple II yet)

Open the CDC port at 115200.

- [ ] Banner:
      `IW-pico build N  YYYY-MM-DD HH:MMZ  <git-hash>` (N/hash must match
      the cmake stamp line) then
      `Apple II ImageWriter -> IPP (PWG). Type `help` on the USB console.`
      plus a `band: …px @300dpi mono, ring N slots` line
- [ ] `status` echoes defaults (letter, 300, mono, auto, autolf on, idle 8s, dhcp)
- [ ] Every console response starts flush at the left margin (CRLF line
      endings — no stair-stepped `status`/`help` output)
- [ ] `status` contains `build N ... up ...` (same N as the banner)
- [ ] No `!! ` lines. (`!! band paper init failed` or `!! bad ipp uri`
      = config corruption → `factory`)
- [ ] Upgrading from older firmware: `status` still shows the old
      `ssid`, but `dpi 300` (v1 240-default migrates; a hand-set
      non-240 dpi is kept)

## 3. Network

```
ssid <YOURSSID>
password <YOURPSK>
country <XX>
```

- [ ] Each answers `ok`
- [ ] `net: joining "<YOURSSID>" (wpa2)` → `net: associated (wpa2); dhcp` →
      `net: up 192.168.x.x` within ~10 s
      (a WPA3-only AP answers on the following `wpa3-sae` attempt)
- [ ] `status` shows `net up` and an address; the address answers
      `ping` from a laptop on the same LAN

Failures: `ssid not found` → 5 GHz/hidden/typo (confirm with `scan`);
`auth failed on wpa2` → wrong PSK (the card then tries `wpa3-sae`);
`auth never acked` on all three suites → AP lockout or the AP is not
answering at all; `no ip` forever → DHCP
range exhausted / MAC filtering (`net static …` to bypass).

## 4. Printer reachability

```
ipp ipp://<addr>:631/ipp/print        (or your CUPS path)
test
```

- [ ] `test: <addr>:631 (ipp) -> http 200 (… ms)` — no `[non-2xx]`.
      A TLS-only printer (Epson, newer HP/Brother/Canon) instead shows
      `test: … plain ipp -> 426 (needs TLS); ipps -> http 200 (… ms);
      printing will use ipps` — that is a pass; `status` then shows
      `tls on`. (TLS is untested on host; this step is its first
      real-hardware check.)
- [ ] `sample` → `sample: queued 1 page(s) (sending)` and **paper
      comes out** with the self-test text

`http 404` → wrong path; `ipps connect failed` → the TLS handshake
failed (try `test` again, check RAM with a reboot, or the printer only
offers TLS 1.0/1.1 which this build does not speak); `connect … failed` → printer firewalled /
port closed; `truncated response` → proxy in the way.

## 5. Persistence

- [ ] Power-cycle the board (unplug USB / Apple II power cycle)
- [ ] Reboots → rejoins Wi-Fi unattended → `sample` prints again
- [ ] Settings identical after cycle (`status`)

## 6. Apple II slot bring-up

Card powered from the Apple II (USB console can stay attached — it
only provides the console, the bus runs off the slot).

- [ ] Insert in slot n, power on Apple II
- [ ] `PR#n` then `PRINT "HELLO"` + `PRINT CHR$(12)` + `PR#0`
- [ ] Page prints within `idle` seconds or at the form feed
- [ ] `PRINT CHR$(27);"~S"` → a status sheet (settings + counters +
      build line) prints on its own page; surrounding text unaffected
- [ ] Bare `ESC` traffic (normal driver init, `ESC @`...) never
      triggers the status page and never prints a blank sheet
- [ ] Graphics page: a BeagleWrite (or any ESC-K) screen dump in
      **Normal** and again in **Near Letter Quality** — bands align,
      no doubled/interleaved bands, **no bell from the Apple II**, and
      nothing drawn on the Apple II screen
      - if it fails: console `trace on`, reproduce the print, `trace
        dump` — captures the decoded command stream plus slot stats
        (`trace ssc` = stats only); keep the dump for diagnosis
- [ ] No garbled output: if doubled lines → `autolf off`; if stair-
      stepped → leave `autolf on` (default)

## 7. Throughput / backpressure soak

- [ ] From the Apple II, dump something big and fast: e.g. a 10-page
      AppleWorks text or an ESC K graphics screen, `PR#n` printing.
- [ ] Watch `status` while printing: `drop p0/i0` must stay **zero**
      — TDRE stalls should pause the Apple II, never lose ink.
- [ ] `sent` increments per page; `failed 0`; `last http 200`
- [ ] 100-page stream (or repeat) stays at `failed 0`

Nonzero `drop` → printer/network too slow: lower `dpi` (e.g. `dpi
120`), improve Wi-Fi placement, or check printer queue.

## 8. Color

```
color color
pwgcolor srgb24
```

- [ ] `sample` prints; then Apple II software that emits ribbon colors
      (`ESC K 1`/`2`/`3`/`4`, e.g. a graphics demo) prints in
      yellow/magenta/cyan/black plus orange/green/purple overlaps —
      no red/blue/violet artifacts, no color on intended-black text
- [ ] `pwgcolor auto` (default): mono pages still print as 1-bit
      (check `status`/sniffed job: `color 1 srgb24` on wire for
      color pages, bitonal for mono)
- [ ] `color mono` restores plain black

## 9. Static IP (optional)

```
net static 192.168.1.200 192.168.1.1 255.255.255.0
```

- [ ] `net: associated; static ip` → `net up 192.168.1.200`; printing
      works. Note: with static IP the gateway is the DNS default —
      prefer IP literals in `ipp`, or name a real resolver below.
- [ ] `net dns 8.8.8.8` (or the LAN resolver) → hostname URIs resolve
      under static IP; bare `net` shows `dns 8.8.8.8`; `net dns clear`
      → `dns (gateway)`; value survives reboot
- [ ] `net dhcp` restores DHCP and printing still works

## 10. Fault injection

- [ ] Unplug printer / kill CUPS mid-print → page reports failed
      (`status`: `failed ≥1`, `last http 0` or 5xx), board stays
      responsive, Apple II keeps printing further pages after the
      printer returns
- [ ] Walk out of Wi-Fi range during print → `drop p…` may increase;
      return → rejoins unattended (console shows `net: …; retrying`)
- [ ] `factory` → all defaults, console still works, `ssid` unset
      prints `net: disabled (set ssid to enable)`

## Sign-off

| Step | Result (P/F) | Notes |
|---|---|---|
| 1 flash | | |
| 2 console | | |
| 3 network | | |
| 4 printer + sample | | |
| 5 persistence | | |
| 6 Apple II basic | | |
| 7 soak / backpressure | | |
| 8 color | | |
| 9 static IP | | |
| 10 faults | | |
