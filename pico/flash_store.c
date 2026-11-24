/* Firmware flash port for the settings store (cfg/cfg.h).
 *
 * Erase/program run with interrupts disabled; the core-1 slot path (a2pico2
 * board loop + SSC glue) is RAM-resident (__time_critical_func throughout,
 * ROM table in .time_critical.firmware, bit masks __not_in_flash), exactly
 * like upstream super-serial-card which flash-writes while printing. */
#include "flash_store.h"

#include "hardware/flash.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "pico.h"

#include <string.h>

/* XIP_BASE is 0x10000000 on RP2350; config offsets are absolute. */
#define FLASH_BASE XIP_BASE

static bool erase_op(void *ctx, uint32_t offset, uint32_t size) {
    (void)ctx;
    if (offset % FLASH_SECTOR_SIZE || size % FLASH_SECTOR_SIZE)
        return false;
    uint32_t save = save_and_disable_interrupts();
    flash_range_erase(offset, size);
    restore_interrupts(save);
    return true;
}

static bool program_op(void *ctx, uint32_t offset, const uint8_t *data,
                       uint32_t len) {
    (void)ctx;
    if (len % FLASH_PAGE_SIZE)
        return false;  // bootrom programs in 256-byte pages
    uint32_t save = save_and_disable_interrupts();
    flash_range_program(offset, data, len);
    restore_interrupts(save);
    return true;
}

static bool read_op(void *ctx, uint32_t offset, uint8_t *out, uint32_t len) {
    (void)ctx;
    if (offset + len > PICO_FLASH_SIZE_BYTES)
        return false;
    memcpy(out, (const void *)(FLASH_BASE + offset), len);
    return true;
}

static iw_flash_if g_store = {NULL, erase_op, program_op, read_op};

const iw_flash_if *iw_flash_store(void) {
    return &g_store;
}
