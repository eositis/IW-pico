// Compact recorder for ImageWriter decoder events (see
// ImageWriter::setTrace).  Header-only, fixed storage, no heap.
//
// Purpose: find out what a program really sends.  `trace on` on the USB
// console arms it, the program prints, `trace dump` shows the decoded
// command sequence -- a handful of lines for a graphics page instead of
// tens of kilobytes of hex.
#ifndef IW_TRACELOG_HPP
#define IW_TRACELOG_HPP

#include <cstdint>
#include <cstdio>
#include <cstring>

class TraceLog {
public:
    static constexpr int kCap = 1600;

    // 8 bytes, 1600 of them: the heap is small (see main.cpp).  Values are
    // clamped to 16 bits; positions and counts in a trace fit comfortably.
    struct Ev {
        char tag;
        uint8_t pad;
        int16_t a;
        int16_t b;
    };
    static int16_t clamp16(int v) {
        return static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }

    void clear() {
        len_ = 0;
        overflow_ = false;
        last_ = false;
    }
    void arm(bool on) {
        on_ = on;
        if (on) clear();
    }
    bool armed() const { return on_; }
    int count() const { return len_; }
    bool overflowed() const { return overflow_; }

    void record(char tag, int a, int b) {
        if (!on_) return;
        if (tag == 't') {  // a printable run is one event: a = char count
            if (last_ && ev_[len_ - 1].tag == 't') {
                ev_[len_ - 1].a++;
                return;
            }
            a = 1;
            b = 0;
        }
        if (len_ >= kCap) {
            overflow_ = true;
            return;
        }
        ev_[len_++] = {tag, 0, clamp16(a), clamp16(b)};
        last_ = true;
    }

    // Calls emit(line) with lines of at most ~96 characters.  Runs of the
    // same event are folded into "xN"; the signature of a graphics page
    // (the same few events per band) is therefore easy to read.
    template <typename Emit>
    void dump(Emit emit) const {
        char line[128];
        size_t used = 0;
        line[0] = '\0';
        int i = 0;
        while (i < len_) {
            // Fold exact repeats.
            int j = i + 1;
            while (j < len_ && ev_[j].tag == ev_[i].tag && ev_[j].a == ev_[i].a &&
                   ev_[j].b == ev_[i].b && ev_[i].tag != 'f' && ev_[i].tag != 'l' &&
                   ev_[i].tag != 'c')
                ++j;
            char tok[40];
            fmt(ev_[i], tok, sizeof tok);
            if (j - i > 1) {
                size_t k = strlen(tok);
                snprintf(tok + k, sizeof tok - k, "x%d", j - i);
            }
            size_t tl = strlen(tok);
            if (used && used + 1 + tl > 96) {
                emit(line);
                used = 0;
                line[0] = '\0';
            }
            if (used) line[used++] = ' ';
            memcpy(line + used, tok, tl + 1);
            used += tl;
            i = j;
        }
        if (used) emit(line);
    }

private:
    static void fmt(const Ev &e, char *o, size_t cap) {
        switch (e.tag) {
        case 'c': snprintf(o, cap, "CR%s", e.a ? "(af)" : ""); break;
        case 'l': snprintf(o, cap, "LF%s", e.a ? "(pend)" : ""); break;
        case 'p': snprintf(o, cap, "FF"); break;
        case 'f': snprintf(o, cap, "feed%+d>y%d", e.a, e.b); break;
        case 'e':
            if (e.a >= 0x20 && e.a < 0x7F) snprintf(o, cap, "ESC-%c", (char)e.a);
            else snprintf(o, cap, "ESC-$%02X", (unsigned)e.a);
            break;
        case 'N': snprintf(o, cap, "%c=%d", (char)e.a, e.b); break;
        case 'P':
            if (e.b >= 0x20 && e.b < 0x7F) snprintf(o, cap, "p%02X:%c", (unsigned)e.a, (char)e.b);
            else snprintf(o, cap, "p%02X:$%02X", (unsigned)e.a, (unsigned)e.b);
            break;
        case 'G': snprintf(o, cap, "GFX[%d*%d]", e.a, e.b); break;
        case 't': snprintf(o, cap, "txt%d", e.a); break;
        case 'S': snprintf(o, cap, "<LOOP-BLOCKED-%dms>", e.a); break;
        case 'B': snprintf(o, cap, "<TDRE-LOW-%dms>", e.a); break;
        case 'I': snprintf(o, cap, "<APPLE-QUIET-%dms>", e.a); break;
        case 'W': snprintf(o, cap, "<APPLE-WAITED-%dms/%dpolls>", e.a, e.b); break;
        default: snprintf(o, cap, "?%c", e.tag); break;
        }
    }

    Ev ev_[kCap];
    int len_ = 0;
    bool on_ = false;
    bool overflow_ = false;
    bool last_ = false;
};

#endif  // IW_TRACELOG_HPP
