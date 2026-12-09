/*

MIT License

Copyright (c) 2025 Oliver Schmidt (https://a2retro.de/)

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

*/

#ifndef _BOARD_H
#define _BOARD_H

#include <stdint.h>

/* Register-level activity counters, written by core 1 (the bus loop) and
 * read by core 0 for `status`.  Plain 32-bit words, so reads are atomic;
 * the numbers are diagnostics, not synchronization. */
typedef struct {
    uint32_t status_reads;   /* reads of the status register ($9) */
    uint32_t tdre_low;       /* ...that reported "transmitter busy" */
    uint32_t worst_streak;   /* longest run of consecutive busy polls */
    uint32_t data_writes;    /* bytes written to the data register */
    uint32_t overruns;       /* data writes while the FIFO was full (lost) */
    uint32_t data_reads;     /* reads of the data register */
    uint32_t cmd_writes;     /* command register writes */
    uint32_t ctl_writes;     /* control register writes */
    uint32_t cmd;            /* last command register value */
    uint32_t ctl;            /* last control register value */
    uint32_t resets;         /* bus resets seen */
    uint32_t worst_busy_us;  /* longest time the transmitter stayed busy */
    uint32_t long_cnt;       /* busy stretches >= 100 ms, ever */
    uint32_t long_us;        /* length of the most recent one, microseconds */
    uint32_t long_polls;     /* status polls during it */
    uint32_t bell_bytes;     /* data bytes equal to 0x07 / 0x87 (Ctrl-G) */
    uint32_t high_bytes;     /* data bytes with bit 7 set */
    uint32_t reg_rd[16];     /* reads per DEVSEL register ($0..$F) */
    uint32_t reg_wr[16];     /* writes per DEVSEL register */
    uint8_t sel_seen[32];    /* $Cn00 page: 8-byte blocks fetched */
    uint8_t strb_seen[256];  /* $C800-$CFFF: 8-byte blocks fetched */
} board_stats_t;

void board_stats(board_stats_t *out);
void board(void);

/* Printing serves 341-0065-A. After board_arm_panel_rom(), the next
 * $CFFF access (the stock epilogue) switches $C800-$C6FF to the panel
 * bootstrap. The slot page itself never changes. Reset clears both. */
void board_arm_panel_rom(void);
void board_use_printer_rom(void);

#endif
