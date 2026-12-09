/* On-card control panel, core 0 side.
 *
 * Esc ~ P arms a ROM bank. The bootstrap in that bank pulls panel_app
 * over the ACIA, then sends CR-terminated console lines. Replies are
 * CR-terminated lines ending with a line that is a single '.'.
 * A lone 0x42 is "bye": we answer 0x42 and put the printer ROM back.
 */
#ifndef IW_PANEL_H
#define IW_PANEL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void panel_arm(void);
void panel_reset(void);
int panel_active(void);
int panel_busy(void);
void panel_rx(uint8_t b);
/* 1 and *b set when a byte is waiting for the Apple II. */
int panel_take_tx(uint8_t *b);

/* NUL-terminated reply, CR-terminated lines, ending in ".\r",
 * except the bye answer which is a single 0x42. Implemented in main.cpp
 * because it reads the live config and counters. */
void panel_answer(const char *line, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
