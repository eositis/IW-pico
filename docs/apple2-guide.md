# iw-pico — Apple II usage guide

How to get paper out of a modern network printer from your Apple IIe /
IIc+ / IIgs with an a2pico2 **Lite W** card, without a computer in the
loop.

---

## 1. How it presents itself

The card emulates an **Apple Super Serial Card** configured for a
printer: the slot ROM is the genuine SSC firmware, and the emulated DIP
switches read as fixed:

| Switch block | Value | Meaning |
|---|---|---|
| DIP 1 | `11101110` | **9600 baud, printer mode** |
| DIP 2 | `01111100` | 1 stop bit, 80 columns, auto-LF |

The `01111100` value deliberately reads **80 columns**, and that is not
a column-width statement — nothing on the card counts columns. It is
how the Super Serial ROM decides whether to echo every output byte to
the Apple II's own screen while printing: 40 columns means "print to
screen too", and with this card that turned graphics data into random
glyphs on your text page and made every `CHR$(7)` inside a graphics
stream ring the Apple II's bell. With the value above the ROM echoes
nothing: graphics bytes are never drawn or belled on the Apple II
screen, and `PR#n` text does not appear there either — output goes to
the paper only, like a real serial printer.

On an Apple IIGS the slot ROM enumerates as **"your card"** in the slot
map. Applesoft and ProDOS 8 `PR#n` output talks to the card the same
way it does on a IIe. The card is not yet compatible with GS/OS. By
default GS/OS only supports an ImageWriter on the built-in serial
ports.

Under DOS and ProDOS, anything that talks to an SSC printer port works: `PR#n` / `Pr#n`,
ProDOS `PR#n` boot, AppleWorks "ImageWriter" drivers, and any software
emitting ImageWriter escape sequences (ESC @, ESC K n, backfeed
graphics, superscripts, 1/6" and 8.5" forms tractors...).

The nominal 9600 baud is cosmetic. The ACIA status register reflects
the Pico's internal buffering: while the rasterizer and the network
keep up, TDRE stays set and the driver streams at full speed; when the
Pico falls behind (slow Wi-Fi, slow printer), TDRE clears and the
Apple II driver pauses — **nothing is ever lost**, printing just
takes a breath.

## 2. Configure the network (USB console)

Connect a USB-C cable to the card and open its CDC serial port at
115200 8N1 (`picocom -b 115200 /dev/tty.usbmodem…`, `minicom`, or on
the PC `mode COM9 /baud=115200`). Everything below is typed there;
each accepted command replies `ok` and is **saved to flash
immediately**.

```
ssid MyWifi
password s3cret
country US
```

Watch the console announce `net: joining "MyWifi"` → `net: associated;
dhcp` → `net: up 192.168.1.123`. A few seconds after that, if no
printer is saved, the card searches the LAN and saves one. A single
printer is saved as it stands, on the encrypted queue when the printer
offers one. When several printers answer, the card saves the first one
that matches the color setting (color is the default). If that is the
wrong printer, run `ipp discover` and then `ipp discover <n>` to select
the right one. A guest network often blocks the search; `ipp find
<ipv4>` probes that address directly. A URI can still be set by hand
(`ipp ipp://192.168.1.50:631/ipp/print`). Then:

```
test      → test: 192.168.1.50:631 (ipp) -> http 200 (43 ms)
sample    → sample: queued 1 page(s) (sending)   ← a page should print
```

### Finding your printer's IPP URI

* **CUPS queue**: open `http://cups-host:631/printers/<name>` — the
  *Connection* field shows e.g. `ipp://cups-host:631/printers/<name>`.
  (Socket/LPD backends are fine; CUPS does the IPP→backend hop.)
* **Printer's own queue**: most network laser printers answer directly
  at `ipp://<address>/ipp/print` or `ipp://<address>/ipp/printer`.
* Port defaults to 631, path to `/`; URI form is
  `ipp[s]://host[:port][/path]`, max 127 chars.

**TLS (ipps).** Many current printers (Epson, and newer HP, Brother,
Canon firmware) refuse plain IPP and answer every request with
`426 Upgrade Required`. You do not need to do anything special: keep
the normal `ipp ipp://host/...` setting. Before the first page the
card sends one small plain request, and if the printer answers 426 it
switches to TLS (direct TLS 1.2 on the same port) and logs
`net: printer requires TLS (http 426); using ipps`. `status` shows
`tls on`; `test` reports both attempts. Setting `ipp ipps://host/...`
explicitly skips the detection. The printer's certificate is **not
verified** (printers ship self-signed certificates and there is no CA to
check against), so the link is encrypted but the printer's identity is
not authenticated. A TLS connection costs about 30 KB of RAM and 1–3 s
for the handshake on each new connection (every page when the printer
closes idle connections).

**Wi-Fi notes:** 2.4 GHz only (CYW43). A join tries WPA2-PSK, then
WPA3-SAE, then WPA/WPA2 mixed, and stays with whichever suite
associates. USB power is enough — the card does not have to be in the
Apple II to join. `country` must match your legal WLAN domain.
**Hostnames are accepted** in the IPP URI — `ipp://office-printer:631/
ipp/print` works whenever something can resolve the name. With DHCP the
card uses the DNS server your router hands out; with a static IP config
the **gateway** is the default. If your gateway is not a resolver, name
one with `net dns <ipv4>` (say `net dns 8.8.8.8`, or your LAN's
resolver) — it is stored and re-applied on every link-up, and
`net dns clear` restores the default. An IP address always works.

**If joining fails**, the console names the reason (and `scan` lists
what the radio actually hears): `ssid not found` → 5 GHz-only or
hidden SSID, typo, or AP on channel 12/13 outside your `country`
(e.g. US scans 1–11; `country DE` allows 1–13); `auth failed on wpa2`
→ wrong password for that suite, and the next retry uses another;
`AP rejected join` → the AP refused the association; a timeout names
the rung it stalled on — `auth never acked` (the AP never answered;
the next retry switches suite, which is what a WPA3-only network
needs), `assoc never acked` (PMF), or `handshake stuck` (EAPOL
blocked). If all three suites stall the same way, power-cycle the AP
in case it locked the card out. `join <n>` after `scan` points the
join straight at that AP's bssid+channel.

### Static IP

```
net static 192.168.1.200 192.168.1.1 255.255.255.0
net dns 192.168.1.10
```
(`net dhcp` switches back; bare `net` shows the current setting. The
resolver reads `dns (dhcp)` on DHCP with no override, `dns (gateway)`
on a static address with no override, or `dns <ipv4>` when one is set.
The second line is optional — only needed when the gateway does not
resolve names.) Once this link is up and no printer is saved, the same
automatic search described above runs and saves one printer. When
several printers are on the network, run `ipp discover` and
`ipp discover <n>` if the one it saved is not the right printer.

## 3. Connect the Apple II

1. Power off and insert the card. It works in any peripheral slot;
   the bus interface decodes whichever slot select you use. Slot 1 is
   recommended for maximum compatibility.
2. Power on, enter Applesoft and print a test line:

   ```
   PR#1
   PRINT "HELLO FROM MY APPLE II"
   PRINT CHR$(12)   ← form feed: page flushes
   PR#0
   ```

3. For software with printer setup menus (AppleWorks, etc.), pick
   the card's slot (slot 1 when the card is there), device **serial**,
   printer type **ImageWriter** — the escape sequences it emits are
   exactly what the engine renders.

**Page flush** happens on a form feed (CHR$ 12) or after `idle`
seconds of silence (default 8 s — `idle 0` disables), because many
drivers buffer to end-of-page. Text that ends without a form feed
therefore appears a few seconds after the last byte. `autolf on`
(default) makes the engine add a line feed after every carriage
return, which is what a real ImageWriter needs — set `autolf off` if
your software sends CR+LF pairs itself, otherwise output will be
double-spaced.

### Printing a status page, and the control panel

`ESC ~ S` still prints a status sheet. From Applesoft, with the card in
slot 1:

```basic
10 PR#1
20 PRINT CHR$(27);"~S"
30 PR#0
```

The firmware swallows those three bytes and prints the report — settings,
network, uptime, counters, build stamp — as its own page. A page already
in flight is closed and sent first. The sequence only counts as a whole:
a lone `ESC`, and ordinary ImageWriter escapes (`ESC @`, `ESC P`,
backfeed graphics), pass through byte for byte. `ESC ~` followed by
anything but `S` or `P` prints literally.

`ESC ~ P` opens the control panel that lives on the card. There is no
separate program to copy onto a disk. After `PR#1`, either of these
starts it:

```basic
PRINT CHR$(27);"~P"
```

or, at the `]` prompt, the Escape key, then `~`, then `P`, then Return.

The card switches in a small bootstrap in place of the usual
`$C800` printer ROM (the slot page, including the `PR#` entry, stays
the Super Serial Card ROM, so printing is unchanged). That bootstrap
reads the panel over the serial port into memory at `$9000` and runs
it. Every screen below, and what each key sends to the card, is in
[Control panel](#4-control-panel).

Choosing Exit returns to the Applesoft prompt with output back on the
screen (`PR#0`, or slot 3 again if 80-column mode was on). The panel
uses `$8F00` through about `$9F00`. A very large Applesoft program that
occupied that memory is overwritten; `SAVE` it first. `ESC ~ S` is not
affected.

## 4. Control panel

The screen is 40 columns and 24 rows. The pictures below are that
screen. The first line of the home screen is inverse. Every other
screen is normal text. Each one starts with `IW-PICO SETUP` on the
left and a short word flush right, then a dashed rule. `0` leaves a
menu (`0 Exit` on the home screen, `0 Back` on the others). On a
prompt, Esc cancels the line and returns to the menu. A command that
finishes shows its reply, a rule, and `any key`; any key returns to
the menu that launched it.

The panel types the same commands as the USB console. It does not keep
a second copy of the settings.

### Home

![Home screen: network status, four menu items, and choice?](images/panel/home.png)

The title row ends with `b` and the build number. The block under it
is the live network, the SSID, the DNS setting (`auto` when none is
stored), the printer, the dpi, color, and page size, and the job
counters. The last row is `http://github.com/eositis/IW-pico`. The
cursor waits after `choice?`.

| Key | Opens |
|---|---|
| `1` | Network |
| `2` | Printer |
| `3` | Diagnostics |
| `4` | Print sample page. Sends `sample` |
| `0` | Exit, back to the Applesoft prompt |

### 1 Network

Once the SSID and password are stored and the link is up, the card
searches for printers on its own if none is saved. One printer on the
LAN is saved automatically. When several are present, it saves the
first one that matches color or mono; if that is the wrong printer,
use **2 Printer → 1 Discover** and pick the right one. The same search
runs after DHCP, a static address, or `join`, because those are what
bring the link up. It does not replace a printer that is already saved.

![Network menu: SSID through Join](images/panel/network.png)

#### 1 SSID

![SSID prompt](images/panel/ssid.png)

Type the network name and Return. The card receives `ssid` plus that
name. At most 32 characters are sent. Return on an empty line, or Esc,
goes back without saving.

#### 2 Password

![Password prompt with the passphrase shown as stars](images/panel/password.png)

Each key is shown as `*`. The card receives `password` plus the
passphrase. The passphrase is stored and is never printed back. It
must be 8 to 63 characters; anything else comes back on the result
screen as `invalid: passphrase must be 8..63 chars`. Esc, or Return
on an empty line, goes back without saving.

#### 3 DHCP

No prompt. The card receives `net dhcp` and then shows the result
screen. A successful change says `ok`.

![Result screen after a command that answered ok](images/panel/result-ok.png)

#### 4 Static address

![Static address prompts for ip, gateway, and mask](images/panel/static.png)

Three lines, in order: `ip?`, `gateway?`, `mask?`. Each accepts at
most 15 characters. Esc or an empty line on any of them goes back
without saving. When all three are filled, the card receives
`net static <ip> <gateway> <mask>`.

#### 5 Country

![Country prompt](images/panel/country.png)

A two-letter WLAN country code. The card receives `country` plus those
two letters. Any other length goes back to the network menu without
saving.

#### 6 DNS

![DNS prompt](images/panel/dns.png)

An IPv4 address is sent as `net dns <address>`. Return on an empty
line sends `net dns clear`, which restores the automatic resolver
(the DHCP server, or the gateway when the address is static). Esc
goes back without sending.

#### 7 Scan

No prompt. The card receives `scan`. The result lists the 2.4 GHz
networks the radio heard: number, name, channel, signal, and whether
the network is open or secured. The join pauses for the survey and
then starts again.

![Scan result](images/panel/result-scan.png)

#### 8 Join

![Join prompt](images/panel/join.png)

The number is from the last scan. The card receives `join` plus that
number, which aims the join at that access point's address and
channel. An empty line or Esc goes back. `join: scan first` means
there is no survey to pick from yet.

### 2 Printer

![Printer menu](images/panel/printer.png)

#### 1 Discover

![Discovery in progress](images/panel/discover-wait.png)

The card receives `ipp discover` and searches the LAN. When the search
finishes, the same screen lists up to four printers. `1` through `9`
sends `ipp discover` plus that number and saves that queue. `0` returns
to the printer menu and leaves the saved queue as it is. With no
printer saved, a single match is saved on its own. With several, the
card probes them and keeps the one that matches color or mono.

![Discovery list](images/panel/discover-list.png)

#### 2 Find by IP

![Find-by-IP prompt](images/panel/find.png)

The card receives `ipp find` plus that address. It probes port 631,
saves the queue the printer reports, and prints the model on the
result screen. Esc or an empty line goes back without probing.

#### 3 DPI

![DPI prompt](images/panel/dpi.png)

The card receives `dpi` plus the number. The accepted range is 72 to
1440. The default is 300. Esc or an empty line goes back.

#### 4 select color/mono

![Color menu](images/panel/color.png)

`1` sends `color color`. `2` sends `color mono`. `0` returns to the
printer menu.

#### 5 select page size

![Page-size menu](images/panel/page.png)

`1` sends `page letter`. `2` sends `page a4`. `0` returns to the
printer menu.

### 3 Diagnostics

![Diagnostics menu](images/panel/diagnostics.png)

`1` sends `trace on`. `2` sends `trace off`. Both then show the result
screen. `0` returns home.

#### 3 View printer diagnostics

![A diagnostic page](images/panel/diag.png)

One full screen: the title row carries `pg n/m`, then a rule, 20 lines
of the report, a rule, and the footer
`space next  p print  s send  0 back`. The report is the build, the
network, the stored settings except the Wi-Fi passphrase, the job
counters, the SSC counters, the heap, and, after a discovery or
`ipp find`, the printer's published identity (make and model, device
id, firmware, the paper size loaded now, and the protocols it
advertised). A trace that is currently held is included. If no
printer has been queried, the page says
`no printer attributes captured`.

Before sending a report about a printer that will not print correctly,
fill the pages the report is built from:

1. Wi-Fi is up, and a printer is saved. The automatic search does this
   when only one printer is on the LAN. When several are present, run
   **1 Discover** (or `ipp find <ip>` from the console) and select the
   printer that misbehaves. Open these pages again and check that the
   make, model, and firmware are on them. `no printer attributes
   captured` means the report has no printer identity yet.
2. Turn the trace on (**1 Trace on**), reproduce the bad print from
   the Apple II, then come back to these pages. The trace of what the
   program sent is included only while it is still held.
3. Press `S`, enter the email address, and wait for `sent`.

If the printer is incompatible, open a ticket at
[github.com/eositis/IW-pico/issues](https://github.com/eositis/IW-pico/issues)
and send the diagnostic report with `S` (or `report send` on the USB
console) so the ticket and the report can be matched by the email
address.

| Key | Effect |
|---|---|
| Space or Return | Next page |
| `0` or `B` | Back to the diagnostics menu |
| `P` | Print this report on the printer. The card receives `diag print` and answers `printing` |
| `S` | Ask for an email, then send the report |

![Email prompt for a diagnostic send](images/panel/email.png)

Esc returns to the page without sending. Return with the line empty
sends `report send`, which uses the address already stored. Typing an
address sends `report send` plus that address, and the address is
stored. It must contain one `@`, no spaces, and at most 63 characters.
The card posts one JSON report to `https://iwprint.ositis.lv/report`.
The Wi-Fi passphrase is not in it. A finished send says `sent`.

![Result after a diagnostic send](images/panel/result-sent.png)

### 4 Print sample page

No prompt. The card receives `sample` and queues one canned page
through the real print path.

![Sample result](images/panel/result-sample.png)

## 5. Color printing

Color is the default. The card sends an sRGB raster, and `ESC K`
selects the ribbon color at any point in the page. Black, yellow,
magenta, cyan, and the overlapping orange, green, and purple come
out as the composite colors you'd see on real ribbon paper. A
black-and-white printer that accepts the color raster prints it in
gray.

```
color mono          ← black ink only, smaller and faster
color color         ← back to color (the default)
```

`color mono` collapses every ribbon strike to black and sends an
8-bit gray page. Use it when the job has no color and you want it
to finish sooner. There is no separate raster-format setting.

## 6. Console reference

```
help status ssid password country ipp net page dpi color
     autolf idle rollback factory reboot test scan join sample trace
     report email [addr] | report send [addr]
     ipp find <ip>   probe that printer and save its queue
     ipp discover    list printers; saves one when none is set
```

| Command | Effect |
|---|---|
| `status` | all settings + live counters (see below) |
| `ssid <name>` / `password <psk>` | Wi-Fi credentials (`psk` alias ok) |
| `country XX` | 2-letter ISO WLAN country code |
| `ipp <uri>` | printer URI, `ipp://host[:port][/path]` |
| `ipp find <ipv4>` | probe port 631 and save the queue (`/ipp/print` and the other usual paths). Prints the model and the formats the printer reported. The full discovery (firmware, loaded page size, protocols) is on the diagnostic pages |
| `ipp discover` | list up to 4 printers (`_ipp._tcp`, then `_ipps._tcp`). The same address once, preferring the encrypted queue. With no printer saved, one match is probed and saved; several are matched to color or mono. A printer that is already saved is probed again so the diagnostic pages get its identity, firmware, and loaded page size; the saved queue is left as it is. `ipp discover <n>` saves that one. On the card the search screen says `discovery in progress`. The result is a menu: `1`–`9` saves that printer and `0` returns to the printer menu. Also runs by itself once Wi-Fi is up and no queue is set |
| `net` / `net dhcp` / `net static ip gw mask` | IP configuration |
| `net dns <ipv4>` / `net dns clear` | DNS resolver override (default: DHCP server, gateway when static) |
| `page letter` / `page a4` | page size |
| `dpi <n>` | render density: 72–1440 (default 300, the network-printer standard) |
| `color color` / `color mono` | color raster (default) or black-only gray, which is faster |
| `autolf on` / `off` | auto line-feed after carriage-return |
| `idle <s>` | flush a silent page after n seconds (0–3600, 0 = never) |
| `rollback <rows>` | backfeed window in band rows, 0–2048 (0 = auto) |
| `report email [addr]` | show or store the address sent with a diagnostic report. One `@`, no spaces, at most 63 characters |
| `report send [addr]` | POST the diagnostic JSON to `https://iwprint.ositis.lv/report`. An address on the line is stored first. Refuses when no address is stored or the network is down. The Wi-Fi passphrase is omitted. A built-in token rides in the `Authorization` header |
| `factory` | erase stored settings, back to defaults |
| `reboot` | warm reboot (`net` changes already re-init themselves) |
| `test` | IPP probe against the configured printer, HTTP status + ms |
| `sample` | queue a canned self-test page through the pipeline |
| `scan` | active 2.4 GHz survey: name, channel, RSSI, open/secured per AP (pauses the join for a few seconds, then rejoins) |
| `trace on` / `off` / `dump` / `ssc` | `on`: record what the Apple II program sends as decoded commands (ESC T16, graphics blocks, CR/LF, feeds); `dump`: print the recorded events plus a slot-counter snapshot; `ssc`: just the live SSC-side stats (FIFO stalls, long polls) — the thing to capture when a program prints wrongly |
| `join <n>` | anchor-join the n-th network from the last `scan` (explicit bssid+channel, skipping the driver's internal select) |

Invalid input is rejected with a `usage:`/`invalid:` message and is
**not** stored; a failed flash write rolls the setting back and says
`save failed: settings NOT stored`.

### Reading `status`

```
ssid MyWifi
psk set
country US
net dhcp
ipp ipp://192.168.1.50:631/ipp/print
page letter  dpi 300  color color
autolf on  idle 8s  rollback auto
build 10 2026-12-01 01:30Z 628210c  up 312s  rx 4815  band live 41  queued 1  drop p0/i0
net up 192.168.1.123  tls off  sent 3  failed 0  last http 200/0x0000  ring 2410  max rx gap …  max tdre-low …
ssc: …
apple waited: …
apple quiet gaps …
data bytes: …
sys: boot power-on  heap free … min …
```

The stored configuration is the block above `build`. From `build`
down is live: the job line, then SSC timing, quiet-gap counts, byte
counts, the boot reason, and the heap. The same report goes to paper
via `ESC ~ S` from the Apple II (section 3). When a DNS override is
stored, the `net` line also ends with `dns <ipv4>`.

| Field | Meaning |
|---|---|
| `build` | firmware build number, UTC build date, git short hash — every build increments the number, so a printed sheet identifies its firmware |
| `up` / `rx` | uptime, bytes received from the Apple II |
| `band live` | rows of page currently in the rolling window |
| `queued` | closed pages waiting to stream (0–2 typical) |
| `drop p…/i…` | **pages dropped / ink rows dropped** — nonzero means the printer or network couldn't keep up and pages were lost. Lower `dpi`, fix Wi-Fi, or check the printer queue |
| `net` | `off` / `joining` / `no ip` / `up <addr>` |
| `tls` | the job stream is using TLS (`ipps://`, or a plain URI that answered 426) |
| `sent` / `failed` | pages accepted by the printer / failed since boot |
| `last http` | HTTP + IPP status of the last job (`200/0x0000` = perfect; `200/0x0408` = HTTP fine but printer rejected) |
| `ring` | bytes buffered awaiting the socket (transient is normal) |

`test` failures read directly: `net down (joining)` — still
associating; `connect h:p failed` — wrong IP/port or printer asleep;
`http 404` — wrong path; `[non-2xx]` — printer rejected the job
(often a full tray or bad queue path).

## 7. Persistence

Settings other than Wi-Fi are journaled to a pair of dedicated flash
sectors (double buffering, CRC + sequence numbers) that sit immediately
below a2pico's shared Wi-Fi record. The SSID and passphrase live in that
shared record, so another a2pico firmware on the same card sees the same
network. Power-cycling the Apple II loses nothing: the card boots,
rejoins the network and prints. `factory` erases the journal and the
shared Wi-Fi record; defaults: Letter, 300 dpi, color, auto-LF on, 8 s
idle, DHCP, country US, no diagnostic email.

Stored settings are versioned. The current record is v4. v1 and v2
have no DNS field and load it as 0 (DHCP's resolver, or the gateway
when the address is static). v3 has DNS and no diagnostic email, so
the email comes up empty. The only value that is actively rewritten is
the v1-era 240 dpi default, which becomes 300 (a v2-era 240 was a
deliberate console choice and stays). Wi-Fi credentials, the IPP URI,
the diagnostic email, and every other deliberate choice survive. The
next `save` rewrites the record as v4.

## 8. Tuning

* **page length**: a letter sheet keeps 64 lines of 6-per-inch text.
  The card starts a new page there. A full 11 in form shows 64.5 lines
  and clips the rest about 5 mm from the bottom edge, so those lines
  never appear on the next sheet.
* **dpi**: 300 is the default and the de-facto standard for network
  printers — most raster engines resample anything else, so 300 is
  both the sharpest and the least surprising. 240 stays available
  (`dpi 240`) and roughly halves wire bytes; color at 300 dpi looks
  crisper but roughly doubles them (srgb24 line ≈ 7.6 KB before
  PackBits) — on a busy 2.4 GHz network watch `drop`/`failed` counts.
* **idle**: set longer (e.g. `idle 30`) for software that prints with
  long pauses mid-page; `idle 0` when the app always sends form feeds.
* **rollback**: the backfeed window. `auto` sizes it to the page;
  increase it (`rollback 2048`) for software that backfeeds far (some
  graphics modes), decrease to save RAM on extreme dpi settings.
* A page that fails (printer offline mid-page) is abandoned cleanly:
  the connection drops, remaining pages stay queued and retry when a
  new job starts; the Apple II side never notices beyond a pause.
