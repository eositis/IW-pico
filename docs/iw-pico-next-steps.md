# IW-pico next steps

Execution plan for the notes in [IW-pico-next-steps.txt](IW-pico-next-steps.txt). The original design lives in [iw-pico_implementation_plan.md](iw-pico_implementation_plan.md); this file is the work that follows it.

Correct the docs, finish printer setup so a user never has to invent an IPP path, then add an Apple II 40-column setup screen with paged on-screen diagnostics. Stopping there is a complete system. The opt-in report inbox comes after. Modem/SSH stays a later mode, not a second stack beside the printer.

Phases 1–6 are in the firmware. The sections below are the record of that work, corrected where the screen or the record version drifted from the code. Phase 7 (modem mode) is not built.

Host tests: `cmake --build build-host -j8` then `ctest --test-dir build-host -E "parity|e2e_host"`. Firmware: `cmake --build build-firmware --target iw-pico`. Hardware behavior stays unverified until the user flashes.

## Already true (do not rebuild)

- Unicast DNS is on. [lwipopts.h](../lwipopts.h) sets `LWIP_DNS 1`. [net/lwip_transport.cpp](../net/lwip_transport.cpp) `resolve()` accepts a numeric address or calls `dns_gethostbyname` and polls until the name is cached. A NULL callback is safe: lwIP only invokes `found` when it is non-NULL. DHCP installs the network's DNS servers. Static IP in [pico/main.cpp](../pico/main.cpp) `net_apply_static()` points DNS at the gateway.
- IPP Get-Printer-Attributes is `ipp_probe()` / `build_get_attrs()` in [pico/main.cpp](../pico/main.cpp). `test` checks the HTTP status. `ipp find` and `ipp discover` keep the attribute record (`g_lastAttrs`) for the diagnostic pages and the report.
- TLS upgrade on HTTP 426, chunked PWG Print-Job, 300 dpi default, and config v2 migration are done.
- DIP SW2 in [apple/board.c](../apple/board.c) is `0b01111100` (not 40-column). That is what stopped the SSC ROM from echoing every output byte to the Apple II screen. [apple2-guide.md](apple2-guide.md) documents that value.

## What is already a library, and what is not

Use the calls below. Do not add a third-party IPP, mDNS, JSON, or HTTP stack.

- Phase 2, DNS override: `dns_setserver()` in lwIP, already linked. No new library.
- Phase 3, `ipp find`: no IPP library exists here or in the Pico SDK. Reuse `ipp_probe()` / `build_get_attrs()` in [pico/main.cpp](../pico/main.cpp). The attribute walk is the same encoding [net/http_ipp.cpp](../net/http_ipp.cpp) already writes (RFC 8010): group tag `0x01` / `0x02` / `0x03` end, then value-tag, u16 name length, name, u16 value length, value. A value-tag below `0x10` means "another value of the previous name". Read the discovery set in `build_get_attrs()` (identity, firmware, loaded media, formats, IPP versions and features, security, color, operations) and stop at `IW_IPP_CAPTURE_MAX` (8192) bytes. Strings are not NUL-terminated in the body. Integer, enum, boolean, octetString, and resolution values are kept as well as text.
- Phase 4, `ipp discover`: this is a library call. lwIP's mDNS app, shipped as the SDK interface library `pico_lwip_mdns`, has `mdns_search_service()` in `lwip/apps/mdns.h`. It sends a PTR browse and delivers each answer to a callback. Do not open a raw UDP PCB and do not set `LWIP_DNS_SUPPORT_MDNS_QUERIES` (that flag only resolves a single `.local` A record). Details and the required `lwipopts.h` edits are in phase 4.
- Phase 5, Apple II panel: not a Pico library. The program is host-built with cc65 (`cl65 -O -t apple2`), which is not part of the Pico SDK and must already be on the machine. It is not linked into the UF2.
- Phase 6, report POST: no JSON library and no lwIP HTTP client. `pico_lwip_http` is plain HTTP and cannot do the required HTTPS. Build the JSON with `snprintf`. POST it with the existing altcp TLS transport (`pico_lwip_mbedtls` / `pico_mbedtls` are already linked). The inbox is Python stdlib only.

## Phase 1 — Documentation matches the firmware

Update user-facing docs only. No code.

- [apple2-guide.md](apple2-guide.md): DIP 2 value `01111100`, and say plainly that this is not the 40-column echo setting, so graphics bytes (including Ctrl-G) are not drawn or belled on the Apple II screen. `PR#n` text also does not echo to the Apple II screen. Mention the Apple IIgs (slot "your card") alongside the IIe. Keep the gateway-as-DNS note, and state that a hostname in `ipp://` is already accepted.
- [README.md](../README.md): same DIP/echo sentence, hostname URIs, `trace` in the command list if the quickstart omits it. Leave the implementation history alone except where a sentence states a wrong current default.
- [iw-pico_implementation_plan.md](iw-pico_implementation_plan.md): add a short status block at the top. Milestones 1–5 are implemented. Correct the assumptions that are now false: default dpi is 300 not 240; Print-Job is chunked HTTP not a pre-known Content-Length; `pwgcolor` auto is bitonal vs srgb24, with `gray8` (alias `gray1`); IPPS on 426 is implemented. Do not rewrite the design narrative.
- [hil-checklist.md](hil-checklist.md): IIgs as a known host; after the text-page step, a graphics print (BeagleWrite normal and NLQ) with no bell and no doubled bands; `trace on` / `trace dump` / `trace ssc` as the diagnostic to capture if it fails.

Acceptance: a reader of the guide can set DIP expectations and a hostname URI without contradicting the source.

## Phase 2 — DNS gaps only

Do not replace `resolve()`.

- Add `net dns <ipv4>` and `net dns clear` in [pico/console.c](../pico/console.c). Store one IPv4 in [cfg/cfg.h](../cfg/cfg.h) / [cfg/cfg.c](../cfg/cfg.c). Bump the record to v3; v1 and v2 still load, missing field means 0 (use DHCP servers, or the gateway when the address is static). Payload is 251 bytes inside a 512-byte record, so one address fits.
- Apply it after the link is up, without clobbering a DHCP-provided server when the field is 0. When it is set, call `dns_setserver(0, ...)`.
- Host test in `tests/native/cfg_test.cpp` for v2→v3 migration. Console test for the new command.
- Guide: hostname example, and `net dns` for the case where the gateway is not a resolver.

Out of scope: mDNS (phase 4), IPv6.

## Phase 3 — Queue path from a known printer IP

User command: `ipp find <ipv4>`. It writes `ipp_uri` on success.

Algorithm, reusing `ipp_probe()`:

1. Try port 631, plain HTTP, paths in order: `/ipp/print`, `/ipp/printer`, `/ipp`, `/`.
2. On HTTP 426, retry that path with TLS (the existing probe already does this for the configured URI).
3. First HTTP 2xx wins. Copy at most 2048 bytes of the IPP body into a caller buffer. Today the probe throws the body away; add an optional capture pointer on the probe result, do not enlarge the always-on job-stream parser.
4. Walk IPP attributes for `printer-uri-supported`. Prefer a value whose path contains `print`. If the attribute is missing, keep the path that returned 2xx.
5. Save that URI through the existing `ipp` commit path and reset TLS autodetect so the next job re-probes.

Also request, while the body is in hand, the discovery set (make and model, device id, firmware, media-ready, formats, IPP versions and features, and the rest of the list in `build_get_attrs()`). Print the model and formats on the console line. Phase 5 shows the full record on the Apple II, paged. Phase 6 sends that same record in the report.

Host test: feed a canned Get-Printer-Attributes body (no sockets) to the attribute walker and the path picker. Firmware trial against the Epson is the user's, after flash.

Console help and the guide: `ipp find 192.168.0.243` instead of asking the user to know `/ipp/print`.

## Phase 4 — Find printers on the LAN

User command: `ipp discover`. Lists up to 4 printers and `ipp discover <n>` saves choice `n` the same way `ipp find` saves a URI.

Call lwIP. Do not write a DNS packet parser.

- Link `pico_lwip_mdns`. In [lwipopts.h](../lwipopts.h) set `LWIP_MDNS_RESPONDER 1` and `LWIP_IGMP 1` (mDNS IPv4 joins 224.0.0.251; IGMP is off today). Leave `LWIP_DNS_SUPPORT_MDNS_QUERIES` unset. Bump `MEMP_NUM_UDP_PCB` from 4 to 5. Leave `MDNS_MAX_SERVICES` at 1 and `MDNS_MAX_REQUESTS` at 2.
- At link-up, under `cyw43_arch_lwip_begin()`: `mdns_resp_init()` once, then `mdns_resp_add_netif(netif_default, "iw-pico")`. The search socket is created by that init, and the response handler dereferences the host struct, so the add is required. Do not call `mdns_resp_add_service`. The card will answer `iw-pico.local`; it will not advertise a printer.
- Browse with `mdns_search_service(NULL, "_ipp", DNSSD_PROTO_TCP, netif, cb, arg, &id)`, wait about 3 seconds while pumping `wait_hook`, then `mdns_search_stop(id)`. Repeat for `"_ipps"`. NULL name means every instance. Run them one after another so a request slot stays free.
- The callback runs inside lwIP. Copy into the 4 static result slots and return. Do not connect, probe, or allocate there. `mdns_search_service` uncompresses PTR and SRV before the callback (`lwip/src/apps/mdns/mdns.c`, `mdns_handle_response`). For SRV, `varpart` is priority u16, weight u16, port u16, then the encoded target name. For A, `varpart` is 4 address bytes. For TXT, `varpart` is length-prefixed strings; read `rp=` and `ty=`. Match answers to one printer by the answer domain, then build `ipp://addr:port/rp` or `ipps://` when the browse was `_ipps`. Default `rp` to `ipp/print` when TXT has none.
- Cap 4 results. No heap growth. If browse returns nothing, say so and point at `ipp find <ip>`. Guest networks often block multicast.
- The host build does not link lwIP. Put the "one answer in, slot updated" step in a plain function that takes type, domain, and `varpart` bytes, and host-test that. The firmware callback is only the adapter. Do not record live multicast in ctest.

```mermaid
flowchart LR
  userIp[ipp find ip]
  userBrowse[ipp discover]
  probe[Get-Printer-Attributes]
  browse["mdns_search_service _ipp._tcp"]
  save[save ipp_uri]
  userIp --> probe --> save
  userBrowse --> browse --> save
```

## Phase 5 — Apple II control panel

This is the last phase required for a complete system. Phase 6, the opt-in report, is separate and is now in the tree.

The panel is not a program the user copies onto a disk. The 2 KB SSC ROM stays the image served while printing, byte for byte. `ESC ~ P` (after `PR#n`, `PRINT CHR$(27);"~P"`, or Escape, `~`, `P`, Return) arms a second image for `$C800–$CEFF` (0x700 bytes) only. The slot page, including the `$Cn07` output entry and the `$CFFF` epilogue, is always the stock ROM. The bootstrap in that bank reads the rest of the panel from the Pico over the ACIA into `$9000` and jumps to it. Exit jumps to the Applesoft warm start with output back on the screen. Reset puts the printer ROM back. `ESC ~ S` is unchanged.

The screen the bootstrap loads (monospaced, inverse title, one prompt line):

```
IW-PICO SETUP          b23
----------------------------------------
NET  up 192.168.1.123 dhcp
SSID MyWifi
DNS  auto
PRN  EPSON ET-4850
     ipps://192.168.0.243:631/ipp/print
     300 dpi color letter
JOB  sent 12 fail 0 drop 0
----------------------------------------
1 Network
2 Printer
3 Diagnostics
4 Print sample page
0 Exit
----------------------------------------
choice?

http://github.com/eositis/IW-pico
```

`DNS` is `auto` when no resolver is stored, otherwise the IPv4. `PRN` is the discovered model, or `printer` when a URI is saved and no attributes have been captured, or `(none)`. The dpi line follows the stored color mode and page size. The last line is the project URL.

Submenus replace the whole screen (title word on the right, then the items):

- Network: `1 SSID`, `2 Password`, `3 DHCP`, `4 Static address`, `5 Country`, `6 DNS`, `7 Scan`, `8 Join`, `0 Back`. The password is typed blind, stored, and never displayed.
- Printer: `1 Discover`, `2 Find by IP`, `3 DPI`, `4 select color/mono`, `5 select page size`, `0 Back`. Discover shows `discovery in progress`, then a menu of up to four printers. `1`–`9` sends `ipp discover <n>`; `0` returns.
- Diagnostics: `1 Trace on`, `2 Trace off`, `3 View printer diagnostics`, `0 Back`. On the pages, `P` prints the report and `S` sends it.

The menu is a thin drawer over the same console commands (`ssid`, `ipp find`, `ipp discover`, `report send`). Do not invent a second config store.

The bootstrap is ca65, target 6502, linked into the UF2. It is not a ProDOS binary and it is not built with `cl65 -t apple2`.

### Diagnostic pages (required in this phase)

"View printer diagnostics" dumps the same facts phase 6 uploads, onto the Apple II text screen, for screenshots. Data, in order, password omitted:

- Build number, git hash, uptime, net state, IP, DNS source.
- Stored config (SSID, country, IPP URI, page, dpi, color, autolf, idle). Never the PSK.
- Job counters: sent, failed, last HTTP/IPP status, drop counts.
- SSC counters from `board_stats()`.
- Heap free and the low-water mark.
- IPP discovery captured by `ipp find` / the last probe. This is the record `report send` posts. It includes make and model, printer name and info, IEEE 1284 device id (brand, model, command set), uuid, DNS-SD name, firmware name and version, printer state and whether it is accepting jobs, media-ready (the loaded page size), media-default and media-supported, document formats and the preferred format, PWG raster types and resolutions, color modes, IPP versions and features, URI security and authentication, compression, PDF versions, sides, operations-supported, charset, language, printer-kind, and pages per minute. `printer-uri-supported` is in the same record. If none have been captured, one page says so. The Wi-Fi passphrase is never on these pages.
- Trace text, only when a trace buffer is held.

Paging is by full screen, not by scrolling a line. Each page is one 40x24 frame a photograph can hold by itself:

- Line 1 is `IW-PICO SETUP` with `pg n/m` on the right.
- Line 2 is a rule.
- 20 lines of content, wrapped at column 40.
- Line 23 is a rule.
- Line 24 is the footer: `space next  p print  s send  0 back`. `P` and `S` do not advance the page.
- SPACE or RETURN advances one page and redraws the whole screen. `0` or `B` returns to the diagnostics menu.

The firmware serves each page as 24 lines. A host test checks that a long fixture splits on 20-line boundaries and that the title carries `pg n/m`.

## Phase 6 — Diagnostic report and inbox

Implemented. Opt-in: nothing is sent until `S` on a diagnostic page, or `report send` on the console. Never send the Wi-Fi PSK. No firmware download and no config apply.

Firmware:

- The journal is v4. `report_email[64]` is appended at offset 255. v1–v3 records still load, with the email empty. The URL is fixed at `https://iwprint.ositis.lv/report`. The bearer token is not a setting; the build embeds [tools/diag-inbox/token](../tools/diag-inbox/token).
- Console: `report email [addr]`, `report send [addr]`. An address must contain one `@`, no spaces, and be at most 63 characters.
- `report send` builds one JSON object, schema 1, and POSTs it with `Content-Type: application/json` and `Authorization: Bearer <token>` over the existing TLS transport (slot 1). Refuse when the email is empty. The server certificate is not checked, same as a printer.
- JSON contents are the phase 5 diagnostic pages, plus `schema` and `email`: build, git hash, uptime; config with `psk` omitted; net state and IP; last HTTP/IPP status; SSC counters from `board_stats()`; the printer discovery record from phase 5; trace text only if a trace buffer is currently held, truncated to 4 KB. Unknown server fields on the response are ignored. The only required response is HTTP 2xx; store nothing from the body.
- Groundwork, not a portal: the schema field and a stable key set are the extension point. Do not add a "suggested config" applier.
- On the diagnostic pages, `P` prints that text as its own sheet and `S` asks for the email (Return keeps the stored one) and sends.

Inbox: [tools/diag-inbox/](../tools/diag-inbox/).

- One Python 3 program, stdlib only (`http.server` + `ssl`). Bind address and cert/key paths are arguments. Check `Authorization: Bearer <token>` against `token`. Write each body to `inbox/<utc-date>/<id>.json` and append a one-line index (time, email, build, printer model). Reply `{"schema":1,"id":"<id>"}`.
- README in that directory: how to run it on Linux or macOS, how to point the card at it, and that this is not a driver portal.

Host test: JSON builder redacts `psk` and includes email. Do not require a live TLS server in ctest.

## Phase 7 — Modem mode: do not build it in this plan

There is not enough RAM to emulate an SSC serial channel with telnet and SSH while the printer is live. The current image is about 703 KB of text and 418 KB of bss. The RP2350 has 520 KB of SRAM. The malloc heap is about 77 KB total, and a TLS handshake already consumes a large part of that. [Zimodem](https://github.com/bozimmerman/Zimodem) is an Arduino/ESP application, not a library; linking it in beside BandPaper and mbedTLS will not fit.

When this is picked up later, the shape is:

- A config flag `mode=printer|modem`, chosen from the panel, applied at boot. Modem boot does not construct BandPaper, the PWG encoder, or the IPP job stream.
- DIP SW1 printer-mode bits flip to communications mode only in that boot.
- Port a small AT subset (ATA, ATD, ATH, ATI) and plain telnet. Do not vendor the Zimodem tree.
- SSH is a separate decision after a modem-only build shows a measured free heap. Do not add a second TLS/SSH stack until that number exists.

## Non-goals

- No OTA updates, no "apply this printer profile" response, no account system.
- No IPv6, no second Wi-Fi stack, no change to the SSC ROM bytes.
- No removal of `trace` or the SSC counters; the phase 5 pages and the phase 6 report use them.
- The inbox and `report send` are phase 6. They file a report. They do not apply a config or download firmware.
