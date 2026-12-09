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

#include <pico/multicore.h>
#include <pico/time.h>

#include <a2pico.h>

#include "board.h"

extern const __attribute__((aligned(4))) uint8_t firmware[];
extern const __attribute__((aligned(4))) uint8_t panel_rom[];

static volatile bool active;
/* Core 0 arms; the next $CFFF (core 1) promotes. Offsets >= $700 stay
 * the stock slot page, so the output entry and the epilogue never change. */
static volatile uint32_t rom_arm;
static volatile uint32_t rom_bank;

void board_arm_panel_rom(void) { rom_arm = 1; }

void board_use_printer_rom(void) {
    rom_arm = 0;
    rom_bank = 0;
}

static volatile uint32_t ser_command;
static volatile uint32_t ser_control;

static volatile board_stats_t stats;
static volatile uint32_t busy_streak;
static volatile uint32_t busy_start_us;

void board_stats(board_stats_t *out) {
    for (unsigned i = 0; i < sizeof *out / sizeof(uint32_t); i++)
        ((uint32_t *)out)[i] = ((volatile uint32_t *)&stats)[i];
}

static const uint8_t __not_in_flash("bits") bits[] = {
    0b11111111,
    0b01111111,
    0b00111111,
    0b00011111};

static volatile uint8_t mask = bits[0b00];

static void __time_critical_func(reset)(bool asserted) {
    if (asserted) {
        active = false;
        rom_arm = 0;
        rom_bank = 0;
        stats.resets++;

        multicore_fifo_drain();
        ser_command = 0b00000000;
        ser_control = 0b00000000;
        mask = bits[0b00];
    }
}

static void __time_critical_func(nop_get)(void) {
}

static void __time_critical_func(ser_dipsw1_get)(void) {
                        // 0001     9600 baud
                        //     00   <zero>
                        //       01 printer mode
    a2pico_putdata(0b11101110);
}

static void __time_critical_func(ser_dipsw2_get)(void) {
                        // 1        1 stop bit
                        //  0       <zero>
                        //   0      no delay
                        //    0     <zero>
                        //     00   not "40 cols": see below
                        //       1  auto-lf
                        //        0 cts line (not dipsw2)
    // Bits 3..2 (read inverted, like every DIP bit here) were 11 = "40
    // cols".  The SSC ROM treats that setting as "echo every output
    // character to the Apple II screen": it calls the monitor's COUT with
    // each byte.  A program printing graphics through the card's BASIC
    // output entry (BeagleWrite does) then has its 0x07 bytes ring the
    // bell -- hundreds per page -- and every other byte scribbles on the
    // text screen.  Any other width setting turns the echo off; the bytes
    // sent to the printer and the line-width handling are unchanged
    // (verified by running the ROM in a 6502 emulator with these values).
    a2pico_putdata(0b01111100);
}

static void __time_critical_func(ser_data_get)(void) {
    stats.data_reads++;
    a2pico_putdata(sio_hw->fifo_rd & mask);
}

static void __time_critical_func(ser_status_get)(void) {
    // SIO_FIFO_ST_VLD_BITS _u(0x00000001)
    // SIO_FIFO_ST_RDY_BITS _u(0x00000002)
    uint32_t st = sio_hw->fifo_st;
    stats.status_reads++;
    if (!(st & 2)) {  // RDY clear: TDRE low, the Apple II must wait
        stats.tdre_low++;
        uint32_t n = ++busy_streak;
        if (n == 1)
            busy_start_us = time_us_32();
        if (n > stats.worst_streak)
            stats.worst_streak = n;
    } else {
        uint32_t n = busy_streak;
        if (n) {
            uint32_t us = time_us_32() - busy_start_us;
            if (us > stats.worst_busy_us)
                stats.worst_busy_us = us;
            if (us >= 100000) {
                stats.long_us = us;
                stats.long_polls = n;
                stats.long_cnt++;
            }
        }
        busy_streak = 0;
    }
    a2pico_putdata((st & 3) << 3);
}

static void __time_critical_func(ser_command_get)(void) {
    a2pico_putdata(ser_command);
}

static void __time_critical_func(ser_control_get)(void) {
    a2pico_putdata(ser_control);
}

static const void __not_in_flash("devsel_get") (*devsel_get[])(void) = {
    nop_get,      ser_dipsw1_get, ser_dipsw2_get,  nop_get,
    nop_get,      nop_get,        nop_get,         nop_get,
    ser_data_get, ser_status_get, ser_command_get, ser_control_get,
    nop_get,      nop_get,        nop_get,         nop_get
};

static void __time_critical_func(nop_put)(uint32_t data) {
}

static void __time_critical_func(ser_data_put)(uint32_t data) {
    stats.data_writes++;
    if ((data & 0x7F) == 0x07)
        stats.bell_bytes++;
    if (data & 0x80)
        stats.high_bytes++;
    if (!(sio_hw->fifo_st & 2))
        stats.overruns++;  // FIFO full: this byte is lost
    sio_hw->fifo_wr = data & mask;
}

static void __time_critical_func(ser_reset_put)(uint32_t data) {
    ser_command &= 0b11100000;
}

static void __time_critical_func(ser_command_put)(uint32_t data) {
    ser_command = data;
    stats.cmd = data;
    stats.cmd_writes++;
}

static void __time_critical_func(ser_control_put)(uint32_t data) {
    ser_control = data;
    stats.ctl = data;
    stats.ctl_writes++;
    mask = bits[(data >> 5) & 0b11];
}

static const void __not_in_flash("devsel_put") (*devsel_put[])(uint32_t) = {
    nop_put,      nop_put,       nop_put,         nop_put,
    nop_put,      nop_put,       nop_put,         nop_put,
    ser_data_put, ser_reset_put, ser_command_put, ser_control_put,
    nop_put,      nop_put,       nop_put,         nop_put
};

void __time_critical_func(board)(void) {
    a2pico_resethandler(&reset);

    while (true) {
        uint32_t pico = a2pico_getaddr();
        uint32_t addr = pico & 0x0FFF;
        uint32_t io   = pico & 0x0F00;      // IOSTRB or IOSEL
        uint32_t strb = pico & 0x0800;      // IOSTRB
        uint32_t read = pico & RW_BIT;      // R/W

        if (read) {
            if (!io) {  // DEVSEL
                stats.reg_rd[addr & 0xF]++;
                devsel_get[addr & 0xF]();
            } else if (!strb) {  // IOSEL
                a2pico_putdata(firmware[addr | 0x0700]);
                stats.sel_seen[(addr & 0xFF) >> 3] = 1;
            } else if (active && (addr != 0x0FFF)) {  // IOSTRB
                uint16_t off = addr & 0x07FF;
                const uint8_t *rom = firmware;
                if (rom_bank && off < 0x700)
                    rom = panel_rom;
                a2pico_putdata(rom[off]);
                stats.strb_seen[(addr & 0x7FF) >> 3] = 1;
            }
        } else {
            uint32_t data = a2pico_getdata();
            if (!io) {  // DEVSEL
                stats.reg_wr[addr & 0xF]++;
                devsel_put[addr & 0xF](data);
            }
        }

        if (io && !strb) {
            active = true;
        } else if (addr == 0x0FFF) {
            active = false;
            if (rom_arm) {
                rom_bank = 1;
                rom_arm = 0;
            }
        }
    }
}
