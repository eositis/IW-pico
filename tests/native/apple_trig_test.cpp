/* ESC ~ S / ESC ~ P must match the high-bit-set bytes Applesoft sends,
 * and those bytes must not be handed to the decoder. */
#include "apple2/trigger.h"

#include <cstdio>
#include <cstdint>
#include <string>

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                  \
        }                                                                \
    } while (0)

static int feed(const uint8_t *bytes, int n, int at_ground, std::string *ink) {
    int st = 0;
    int kind = IW_TRIG_NONE;
    ink->clear();
    for (int i = 0; i < n; i++) {
        uint8_t out[3];
        int out_n = 0;
        int k = iw_apple_trig_byte(&st, bytes[i], at_ground, out, &out_n);
        if (k)
            kind = k;
        ink->append(reinterpret_cast<char *>(out), (size_t)out_n);
    }
    return kind;
}

int main() {
    std::string ink;
    const uint8_t hi_p[] = {0x9B, 0xFE, 0xD0}; /* ESC ~ P, bit 7 set */
    const uint8_t lo_p[] = {0x1B, 0x7E, 0x50};
    const uint8_t hi_s[] = {0x9B, 0xFE, 0xD3}; /* ESC ~ S */
    const uint8_t lo_s[] = {0x1B, 0x7E, 0x53};

    CHECK(feed(hi_p, 3, 1, &ink) == IW_TRIG_PANEL);
    CHECK(ink.empty());
    CHECK(feed(lo_p, 3, 1, &ink) == IW_TRIG_PANEL);
    CHECK(ink.empty());
    CHECK(feed(hi_s, 3, 1, &ink) == IW_TRIG_STATUS);
    CHECK(ink.empty());
    CHECK(feed(lo_s, 3, 1, &ink) == IW_TRIG_STATUS);
    CHECK(ink.empty());

    /* Not a trigger: the borrowed ESC ~ is real ink, plus the third byte. */
    const uint8_t not_trig[] = {0x9B, 0xFE, 'X'};
    CHECK(feed(not_trig, 3, 1, &ink) == IW_TRIG_NONE);
    CHECK(ink.size() == 3);
    CHECK((uint8_t)ink[0] == 0x1B && (uint8_t)ink[1] == '~' && ink[2] == 'X');

    /* Inside graphics the same three bytes are data, high bit included. */
    CHECK(feed(hi_p, 3, 0, &ink) == IW_TRIG_NONE);
    CHECK(ink.size() == 3);
    CHECK((uint8_t)ink[0] == 0x9B && (uint8_t)ink[1] == 0xFE &&
          (uint8_t)ink[2] == 0xD0);

    /* A lone ESC held, then a normal character, emits both. */
    int st = 0;
    uint8_t out[3];
    int out_n = 0;
    CHECK(iw_apple_trig_byte(&st, 0x9B, 1, out, &out_n) == IW_TRIG_NONE);
    CHECK(out_n == 0 && st == 1);
    CHECK(iw_apple_trig_byte(&st, 0xC1, 1, out, &out_n) == IW_TRIG_NONE);
    CHECK(st == 0 && out_n == 2);
    CHECK(out[0] == 0x1B && out[1] == 0xC1);

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("apple_trig ok\n");
    return 0;
}
