#include "pico/panel.h"

#include <cstring>

/* The program the bootstrap copies to $9000. Linked from the
 * build-generated blob. */
extern "C" {
#include "apple/board.h"
extern const uint8_t panel_app[];
extern const uint8_t panel_app_end[];
}

enum {
    PH_OFF = 0,
    PH_SYNC,
    PH_IMG,
    PH_LINE,
    PH_TX
};

static int ph;
static int busy;
static int bye;
static int imgStep;
static size_t imgPos;
static size_t imgLen;
static const uint8_t *img;

static char line[120];
static size_t lineLen;

static char reply[1600];
static size_t replyLen;
static size_t replyPos;

void panel_arm(void) {
    if (ph != PH_OFF)
        return;
    img = panel_app;
    imgLen = (size_t)(panel_app_end - panel_app);
    imgStep = 0;
    imgPos = 0;
    lineLen = 0;
    replyLen = 0;
    replyPos = 0;
    bye = 0;
    ph = PH_SYNC;
    board_arm_panel_rom();
}

void panel_reset(void) {
    ph = PH_OFF;
    busy = 0;
    bye = 0;
    lineLen = 0;
    replyLen = 0;
    replyPos = 0;
    board_use_printer_rom();
}

int panel_active(void) { return ph != PH_OFF; }

int panel_busy(void) { return busy; }

int panel_take_tx(uint8_t *b) {
    if (!b)
        return 0;
    if (ph == PH_IMG) {
        if (imgStep == 0) {
            *b = 0x5A;
            imgStep = 1;
            return 1;
        }
        if (imgStep == 1) {
            *b = (uint8_t)(imgLen & 0xFF);
            imgStep = 2;
            return 1;
        }
        if (imgStep == 2) {
            *b = (uint8_t)((imgLen >> 8) & 0xFF);
            imgStep = 3;
            imgPos = 0;
            return 1;
        }
        if (img && imgPos < imgLen) {
            *b = img[imgPos++];
            return 1;
        }
        ph = PH_LINE;
        return 0;
    }
    if (ph == PH_TX) {
        if (replyPos < replyLen) {
            *b = (uint8_t)reply[replyPos++];
            if (replyPos >= replyLen && bye)
                panel_reset();
            return 1;
        }
        ph = PH_LINE;
    }
    return 0;
}

void panel_rx(uint8_t b) {
    if (ph == PH_SYNC) {
        if (b == 0xA5)
            ph = PH_IMG;
        return;
    }
    if (ph != PH_LINE)
        return;
    if (lineLen == 0 && b == 0x42) {
        reply[0] = 0x42;
        reply[1] = '\0';
        replyLen = 1;
        replyPos = 0;
        bye = 1;
        ph = PH_TX;
        return;
    }
    if (b == '\n')
        return;
    if (b == '\r') {
        line[lineLen] = '\0';
        busy = 1;
        panel_answer(line, reply, sizeof reply);
        busy = 0;
        lineLen = 0;
        if (reply[0] == '\0') {
            reply[0] = '.';
            reply[1] = '\r';
            reply[2] = '\0';
        }
        replyLen = std::strlen(reply);
        replyPos = 0;
        ph = PH_TX;
        return;
    }
    if (lineLen + 1 < sizeof line)
        line[lineLen++] = (char)(b & 0x7F);
}
