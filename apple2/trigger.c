#include "apple2/trigger.h"

int iw_apple_trig_byte(int *st, uint8_t b, int at_ground,
                       uint8_t *out, int *out_n) {
    uint8_t c = (uint8_t)(b & 0x7Fu);
    *out_n = 0;
    if (*st == 1) {
        if (c == '~') {
            *st = 2;
            return IW_TRIG_NONE;
        }
        *st = 0;
        out[(*out_n)++] = 0x1b;
    } else if (*st == 2) {
        *st = 0;
        if (c == 'S')
            return IW_TRIG_STATUS;
        if (c == 'P')
            return IW_TRIG_PANEL;
        out[(*out_n)++] = 0x1b;
        out[(*out_n)++] = '~';
    }
    if (c == 0x1b && at_ground) {
        *st = 1;
        return IW_TRIG_NONE;
    }
    out[(*out_n)++] = b;
    return IW_TRIG_NONE;
}
