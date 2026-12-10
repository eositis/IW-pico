#ifndef IW_TEXTSHEET_HPP
#define IW_TEXTSHEET_HPP

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "bandpaper.hpp"
#include "imagewriter.hpp"

// Paint a text sheet (the sample page, the diagnostic printout) through
// the ImageWriter into the row ring, pacing the writes so no ink is lost.
//
// What the ring can hold. A line is painted column by column, so while it
// is being painted its own top rows are still open: the rollback window
// must be at least one glyph tall (9 pins at 1/72 in, 38 rows at 300 dpi).
// A text sheet never backfeeds, so it runs with that and nothing more
// (the configured rollback is put back at the end). The streamer takes a
// row only once it is `rollback` rows behind the deepest ink, so the ring
// always carries about that many rows of unsent ink.
//
// A line starts one pitch (dpi/6 rows) below the previous one, but the
// previous line may have inked only its top few pins, so the new line can
// reach pitch + glyph - 4 rows past the last ink. Each blank line in
// front adds another pitch. Those rows must not wrap onto slots that
// still hold unsent ink, so before every byte the ring is drained until
// that much room is free.
//
// A color ring at 300 dpi has 128 slots. That is 40 + 50 + 34 for a
// line, and no room for a blank line. Blank lines beyond what the ring can
// carry are left out. Without that the line after a blank line loses its
// top rows.
//
// canDrain(): true while the streamer can free rows (a page is streaming,
//             or the network is up so one can start).
// wait(first): run the streamer for one slice. `first` is true on the
//             first call of a stall, so the caller can start its timeout.
//             Return false to give up waiting; the sheet then paints on
//             and the ring drops whatever it cannot hold.
//
// The sheet starts with two blank lines while the ring is empty. The
// printer leaves the top few millimetres unprinted, so a line at the very
// top never appears.
template <class CanDrain, class Wait>
void iw_text_sheet(ImageWriter &iw, BandPaper &band, const char *txt,
                   CanDrain canDrain, Wait wait) {
    static const char crlf[2] = {'\r', '\n'};
    static const uint8_t esc_reset[2] = {0x1b, 'c'};
    static const uint8_t ff = 0x0c;

    const int ring = band.ringSlots();
    const int savedRollback = band.params().rollback;
    int step = band.dpi() / 6;  // rows from one text line to the next
    if (step < 1)
        step = 1;
    const int glyph = (band.dpi() * 180 + 1439) / 1440;
    int rollback = glyph + 2;
    if (rollback > savedRollback)
        rollback = savedRollback;
    band.setRollback(rollback);

    // Rows a line can reach past the last ink, with `blanks` empty lines
    // in front of it.
    auto reach = [&](int blanks) { return (blanks + 1) * step + glyph - 4; };

    // The most blank lines in a row the ring can carry in front of a line.
    int maxBlanks = 0;
    while (rollback + reach(maxBlanks + 1) <= ring)
        maxBlanks++;

    bool waiting = false;
    auto gate = [&](int blanks) {
        int limit = ring - reach(blanks);
        if (limit < rollback)
            limit = rollback;
        if (band.occupiedRows() <= limit) {
            waiting = false;
            return;
        }
        while (band.occupiedRows() > limit && canDrain()) {
            bool first = !waiting;
            waiting = true;
            if (!wait(first))
                break;
        }
    };
    auto put = [&](const void *bytes, size_t n, int blanks) {
        const uint8_t *b = static_cast<const uint8_t *>(bytes);
        for (size_t i = 0; i < n; i++) {
            gate(blanks);
            iw.write(b + i, 1);
        }
    };

    put(esc_reset, sizeof esc_reset, 0);
    put(crlf, sizeof crlf, 0);
    put(crlf, sizeof crlf, 0);

    const char *p = txt ? txt : "";
    int run = 0;  // blank lines seen since the last text line
    while (*p) {
        const char *line = p;
        const char *nl = std::strchr(p, '\n');
        const char *end = nl ? nl : p + std::strlen(p);
        size_t len = static_cast<size_t>(end - line);
        if (len && line[len - 1] == '\r')
            len--;
        p = nl ? nl + 1 : end;
        if (len == 0) {
            run++;
            continue;
        }
        int blanks = run > maxBlanks ? maxBlanks : run;
        run = 0;
        for (int i = 0; i < blanks; i++)
            put(crlf, sizeof crlf, 0);
        // 128 bytes at a time; the decoder wraps at column 80 by itself.
        size_t off = 0;
        while (off < len) {
            size_t take = len - off > 128 ? 128 : len - off;
            put(line + off, take, blanks);
            put(crlf, sizeof crlf, blanks);
            off += take;
            blanks = 0;
        }
    }
    iw.write(&ff, 1);
    iw.finish();
    band.finish();
    band.setRollback(savedRollback);
}

#endif
