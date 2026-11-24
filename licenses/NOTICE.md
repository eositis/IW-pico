# Vendored sources and license notices

## gs2print core (iwcore/imagewriter.* iwcore/glyphs.* iwcore/page.* iwcore/job.* iwcore/gs2print.h)
Vendored unmodified from https://github.com/jawaidbazyar2/gs2print (commit fetched
2026-11-23). **The upstream repository ships no LICENSE file.** This project
includes it for the user's personal project on the understanding that the user
will obtain reuse permission from the author; treat redistribution of this
repository as blocked until that permission is confirmed.

Glyph tables (iwcore/glyphs.cpp) derive from mikedaley/web-a2e (MIT); see
https://github.com/mikedaley/web-a2e.

## Apple II ROM (apple/341-0065-A.bin, apple/*.c apple/incbin.S)
Apple Super Serial Card ROM and the super-serial-card bridge firmware
(https://github.com/oliverschmidt/super-serial-card, BSD-style LICENSE retained
as apple/LICENSE.super-serial-card), vendored from Oliver Schmidt's repositories.

## a2pico runtime (pico/a2pico/)
Vendored verbatim (byte-identical) from https://github.com/oliverschmidt/a2pico
at commit 09aacfac7c8ecfd338c8ec7681053759b6307ed7 (MIT; text retained as
pico/a2pico/LICENSE.a2pico).  Vendored files: a2pico.h/.c, a2pico1.c,
a2pico2.c, a2pico2.pio, CMakeLists.txt, boards/.  Update the vendored tree by
re-copying from that repository; no local patches to carry forward.

## Format references (docs/)
PWG 5102.4-2012 raster format (PWG, royalty-free implementation spec),
RFC 8010 / RFC 8011 (IETF, standardization), CUPS 2.4 raster writer
(Apache-2.0 style license; used as the authoritative byte-level reference for
image/pwg-raster wire compatibility).
