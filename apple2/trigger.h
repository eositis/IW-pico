/* Apple II in-band triggers: ESC ~ S (status page) and ESC ~ P (panel).
 *
 * Applesoft's OUTDO sets bit 7 before COUT, and the stock SSC ROM writes
 * that byte to the ACIA unchanged. Comparisons use the low 7 bits. A match
 * starts only between ImageWriter commands (at_ground); once ESC is held,
 * the next two bytes are matched either way so a trigger is not split.
 * Bytes that are not part of a completed trigger are returned for the
 * decoder, including a cancelled ESC or ESC ~. */
#ifndef IW_APPLE_TRIGGER_H
#define IW_APPLE_TRIGGER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    IW_TRIG_NONE = 0,
    IW_TRIG_STATUS = 1, /* ESC ~ S swallowed */
    IW_TRIG_PANEL = 2   /* ESC ~ P swallowed */
};

/* *st is 0 idle, 1 saw ESC, 2 saw ESC ~. out[] holds up to 3 bytes that
 * must be passed to the decoder. *out_n is 0 when a trigger completes. */
int iw_apple_trig_byte(int *st, uint8_t b, int at_ground,
                       uint8_t *out, int *out_n);

#ifdef __cplusplus
}
#endif
#endif
