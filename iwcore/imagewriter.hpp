#ifndef GS2_IMAGEWRITER_HPP
#define GS2_IMAGEWRITER_HPP

#include "glyphs.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

// The page the head is printing on. Coordinates are platen dots at 1440 dpi,
// origin at the left of the 8 inch printable width, y growing down.
class Paper {
public:
    virtual ~Paper() = default;
    virtual void ink(int x, int y, int w, int h, unsigned planes) = 0;
    virtual void formFeed() = 0;
};

// ImageWriter II decoder. One byte changes state. write() never waits for
// a byte it has not been given.
class ImageWriter {
public:
    explicit ImageWriter(Paper *paper);

    void write(const uint8_t *bytes, size_t len);
    // Drop a half-received command and strike any buffered line.
    void finish();
    // The page was closed by the host rather than by a form feed (idle
    // flush: nothing arrived for a while, so the sheet is considered
    // done).  Send the head to the top of the next sheet *without*
    // calling Paper::formFeed() -- the Paper side already closed the page.
    // A real ImageWriter keeps its position across such a pause; one
    // sheet per IPP job has no use for that, and would otherwise start the
    // next print where the last one ended.
    void newPage();
    void sync();
    // Power-on SW1-8. Closed adds a line feed after CR.
    void setAutoLineFeed(bool on);
    // Printer-to-host bytes produced since the last take. Copies at most
    // cap and leaves the rest.
    size_t takeReply(uint8_t *buf, size_t cap);

    int lineHeight() const { return lineHeight_; }
    bool pendingFeed() const { return pendingCR_; }
    // True between commands: the next byte starts a new control code or a
    // printable character, never graphics/custom-font data or a command
    // argument.  Lets a caller watch for an in-band trigger without
    // tripping over binary data that happens to look like one.
    bool atGround() const { return state_ == State::Ground && !deselected_; }

    // Diagnostic hook: one call per decoder event, no allocation, a null
    // check when unset.  tag: 'c' CR (a=1 feed armed), 'l' LF, 'p' form
    // feed, 'f' paper feed (a=dots, b=y after), 'e' ESC command char,
    // 'N' numeric command (a=cmd char, b=value), 'P' one-byte parameter
    // (a=cmd, b=byte), 'G' graphics block (a=columns, b=repeat mult),
    // 't' printable character.
    using TraceFn = void (*)(void *ctx, char tag, int a, int b);
    void setTrace(TraceFn fn, void *ctx) {
        trace_ = fn;
        traceCtx_ = ctx;
    }

private:
    enum class State {
        Ground,
        Escape,
        Param,
        Number,
        ImgCount,
        ImgData,
        RepeatChar,
        RepeatCol,
        TabSet,
        TabClear,
        Switch,
        CustomKey,
        CustomWidth,
        CustomData
    };

    enum class Quality { Draft, Corr, Nlq };
    enum class Script { None, Super, Sub };
    enum class CustomFont { None, Low, High };

    struct CustomChar {
        bool wireTop = true;
        std::vector<uint8_t> data;
    };

    struct Rect {
        int x, y, w, h;
    };
    // A graphics line can produce thousands of rects (8 per column); held
    // until CR/LF they would take more heap than the RP2350 has spare once a
    // TLS session is up.  Past this many the line is inked early; ink order
    // within a line does not matter.
    static constexpr size_t kMaxLineRects = 768;
    void trimLine() {
        if (line_.size() >= kMaxLineRects) flushLine();
    }

    void byteIn(uint8_t raw);
    void ground(uint8_t ch);
    void handleEsc(uint8_t ch);
    void paramByte(uint8_t ch);
    void numberByte(uint8_t ch);
    void dispatchNumber();
    void beginNumber(uint8_t cmd, int digits);
    void imgCountByte(uint8_t ch);
    void imgDataByte(uint8_t raw);
    void tabByte(uint8_t ch, bool set);
    void switchByte(uint8_t raw);
    void applySwitches();
    void customWidth(uint8_t ch);
    void customData(uint8_t raw);

    void emitChar(unsigned code);
    void graphicsColumn(uint8_t bits, int dotW);
    void strokeGlyph(const uint32_t *cols, int n, int rows, int hDpi, int vDpi,
                     int x, int y, int xScale, bool half);
    void feed(int dots);
    void carriageReturn();
    void lineFeed();
    void formFeed();
    void releasePendingFeed();
    void flushLine();
    void cancelLine();

    int charAdvance() const;
    int gfxDotW() const;
    int colDots() const;
    Quality effective() const;
    IwLocale locale() const;

    Paper *paper_;
    State state_ = State::Ground;
    TraceFn trace_ = nullptr;
    void *traceCtx_ = nullptr;
    void tr(char tag, int a = 0, int b = 0) {
        if (trace_) trace_(traceCtx_, tag, a, b);
    }

    int x_ = 0;
    int y_ = 0;
    int left_ = 0;
    int formH_;
    int lineHeight_;
    int feedDir_ = 1;
    int lastAdvance_ = 0;
    bool pendingCR_ = false;
    // Auto-LF is on, yet the program closes lines with explicit CR+LF
    // (a CR was followed by an LF that consumed the armed feed).  Such a
    // program is written for a printer with auto-LF off, so later CRs must
    // not feed on their own: BeagleWrite-style "LF, CR, ESC G data" would
    // otherwise be pushed one extra line down by the CR.  Cleared per page
    // (newPage), by ESC c and by switch changes.
    bool crlfSeen_ = false;

    Quality quality_ = Quality::Draft;
    bool proportional_ = false;
    bool bold_ = false;
    bool underline_ = false;
    bool halfHeight_ = false;
    bool doubleWidth_ = false;
    Script script_ = Script::None;
    bool mouseText_ = false;
    // Factory SW1-8 is open: a CR returns the head and does not feed.
    bool autoLF_ = false;
    bool crBeforeLF_ = true;
    bool includeEighth_ = false;
    bool slashedZero_ = false;
    bool selectEnabled_ = false;
    bool deselected_ = false;
    int propSpacing_ = 0;
    int pendingDots_ = 0;
    int customMax_ = 8;
    CustomFont customFont_ = CustomFont::None;
    // Bit 0 yellow, bit 1 magenta, bit 2 cyan, bit 3 black. Power-on is black.
    unsigned colorMask_ = 1u << 3;

    // Pitch index 0..7: extended, pica, elite, semicondensed, condensed,
    // ultracondensed, proportional pica, proportional elite.
    int pitch_ = 1;

    // Group A image of DIP SW1. Bit 7 is A-8 / SW1-8. $50 leaves that bit
    // open and keeps A-7 and A-5 closed.
    uint8_t swA_ = 0x50;
    uint8_t swB_ = 0x20;

    uint8_t paramCmd_ = 0;
    uint8_t numCmd_ = 0;
    int numLeft_ = 0;
    int numAcc_ = 0;
    int gfxLeft_ = 0;
    int gfxAcc_ = 0;
    int gfxMul_ = 1;
    int imgLeft_ = 0;
    int imgDotW_ = 18;

    int tabAcc_ = 0;
    bool tabDig_ = false;
    std::vector<int> tabList_;
    std::vector<int> tabs_;

    int swPos_ = 0;
    uint8_t swFirst_ = 0;
    bool swClose_ = false;

    uint8_t customKey_ = 0;
    bool customTop_ = true;
    int customLeft_ = 0;
    std::vector<uint8_t> customBuf_;
    std::unordered_map<uint8_t, CustomChar> custom_;

    std::vector<Rect> line_;
    std::vector<uint8_t> reply_;
};

#endif
