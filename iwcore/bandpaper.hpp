#ifndef IW_BANDPAPER_HPP
#define IW_BANDPAPER_HPP

#include <cstddef>
#include <cstdint>

#include "imagewriter.hpp"

// A Paper backed by a ring of row slots instead of full page bitmaps.
//
// The ImageWriter decoder paints rectangles through ink() exactly as it does
// through the desktop Page; BandPaper translates grid coordinates the same
// way Page::fill does (integer divide by 1440/dpi, plus the kOriginX platen
// offset) and ORs bits into packed rows held in a caller-owned arena.
//
// Rows are keyed by a global absolute output-row counter that runs
// continuously across pages, so a new page never overwrites rows of an older
// page that have not been transmitted yet. A row is still open for re-ink
// (backfeed) until the frontier passes it: the frontier trails the deepest
// painted row by the rollback allowance. A row slot is freed only when the
// streamer has copied the row out (noteStreamed), which is what gives the
// main loop its backpressure signal.
//
// Storage layout per slot: `planes` consecutive rows of bytesPerLine bytes
// (plane 0 first). Mono mode keeps only the black plane: any ink with a
// non-zero plane mask prints as black, matching a monochrome ImageWriter.
class BandPaper : public Paper {
public:
    enum PageSize { PAGE_LETTER = 0, PAGE_A4 = 1, PAGE_COUNT = 2 };

    struct Params {
        int dpi = 300;        // 72..1440; the EPSON IPP endpoint only
                              // accepts 300 for full-letter PWG raster.
                              // Divisor values (720, 120, ...) keep exact
                              // Page::fill parity; others map by coverage.
        PageSize size = PAGE_LETTER;
        bool color = false;   // keep all 4 planes for srgb24 compositing
        int ringSlots = 768;  // row slots in the ring
        int rollback = 384;   // rows a backfeed may still rewrite
    };

    static bool validParams(const Params &p);
    static size_t arenaBytes(const Params &p);
    static int widthPx(const Params &p);
    static int heightPx(const Params &p);
    static int bytesPerLine(const Params &p);

    bool init(const Params &p, uint8_t *arena, size_t arenaSize);
    // Discard all state; used by the console and after unrecoverable errors.
    void reset();

    // --- Paper ---
    void ink(int x, int y, int w, int h, unsigned planes) override;
    void formFeed() override;
    // Close a trailing dirty page (or a first page if nothing printed),
    // matching the gs2_job finish rule. Call after ImageWriter::finish().
    void finish();

    // --- status ---
    bool didPrint() const { return printed_; }
    // Closed pages waiting for the streamer.
    int pagesQueued() const { return qCount_; }
    uint32_t droppedInkRows() const { return droppedInk_; }
    uint32_t droppedPages() const { return droppedPages_; }

    // --- row stream, single consumer ---
    struct Row {
        const uint8_t *data;  // plane 0 of the row, blank => nullptr
        bool blank;
    };
    // Start streaming the next page: a closed page from the queue if there
    // is one, otherwise the *open* page as soon as it has any ink.  Rows
    // then flow while the Apple II is still printing (only rows past the
    // commit frontier wait), so the ring only has to hold the rollback
    // window, not a whole page -- a letter page is 3300 rows at 300 dpi
    // against a 512-slot ring.  Closing an open page that is already being
    // streamed does not queue it again.  False if nothing is streamable.
    bool streamStart();
    // streamStart() would succeed now (closed page queued, or open page
    // with ink not yet claimed by the streamer).
    bool streamable() const {
        return !streamOpen_ && (qCount_ > 0 || (curDirty_ && !openStream_));
    }
    bool streamActive() const { return streamOpen_; }
    // More rows of the active page can be handed off right now.
    bool rowReady() const;
    // Hand off the row at the cursor. False when nothing is ready.
    bool nextRow(Row *out);
    // The streamer copied n handed-off rows to the network; frees their
    // slots. Call in order.
    void noteStreamed(int n);
    // Expand one handed-off color row (4 packed 1bpp planes in order
    // Y, M, C, K; a set bit is ink) to srgb24: exactly widthPx pixels,
    // 3 bytes each.  Ink absorbs its complement: C(+K) kills red, M(+K)
    // green, Y(+K) blue, so a lone yellow pixel is {255,255,0}.
    static void compositeSrgb24(const uint8_t *planes, int bpl, int widthPx,
                                uint8_t *rgb);

    // All heightPx() rows of the active page handed off.
    bool pageDone() const {
        return streamOpen_ && streamCursor_ >= curPageEnd_;
    }
    // Release the finished page so streamStart() can pop the next one.
    bool streamEnd() {
        if (!streamOpen_ || !pageDone()) return false;
        streamOpen_ = false;
        return true;
    }

    // --- backpressure for the byte pump ---
    // Committed rows whose slots the streamer has not freed yet.
    int liveRows() const { return frontier_ - freedMark_; }
    // Slots a slot-for-row mapping must keep distinct right now: every row
    // from the oldest unfreed one up to the deepest painted row.  That is
    // liveRows() *plus* the rollback window (rows past the frontier are
    // painted but not yet streamable), so it is what must fit in the ring.
    int occupiedRows() const {
        int32_t top = maxRow_ > frontier_ ? maxRow_ : frontier_;
        return static_cast<int>(top - freedMark_);
    }
    // Worst-case rows a single input byte can add to occupiedRows(): the CR
    // that prints a line inks its glyph rows below whatever line feeds
    // (auto-LF plus an explicit LF = two 1/6") moved the head since the
    // last print.  About half an inch of rows plus a little slack.
    static int burstRowsFor(int dpi) { return dpi / 2 + 16; }
    // Stop pulling bytes from the SSC FIFO while true. burstRows is the
    // worst-case rows one already-buffered byte can ink (burstRowsFor).
    // Judged on occupiedRows(), not liveRows(): ink that lands on a slot
    // still holding an older row is dropped (visible as half-height text).
    // The limit never falls below rollback+8: the streamer can always free
    // down to the rollback window, so feeding cannot stall for good when a
    // small ring (high dpi / color) cannot honor the whole burst.
    bool backpressured(int burstRows) const {
        int limit = p_.ringSlots - burstRows;
        int floor = p_.rollback + 8;
        if (limit < floor) limit = floor;
        return occupiedRows() > limit;
    }

    const Params &params() const { return p_; }
    // Backfeed window for ink painted from now on. Text that never reverse
    // feeds can run with one glyph's height, so the streamer may take rows
    // sooner. The commit frontier only moves forward, so this is safe to
    // change between lines.
    void setRollback(int rows) { p_.rollback = rows < 0 ? 0 : rows; }    int dpi() const { return p_.dpi; }
    int planes() const { return p_.color ? 4 : 1; }
    int bytesPerLine() const { return bpl_; }
    int widthPx() const { return widthPx_; }
    int heightPx() const { return heightPx_; }
    int ringSlots() const { return p_.ringSlots; }

private:
    void closePage();
    uint8_t *rowSlot(int slot) const {
        return store_ + static_cast<size_t>(slot) * rowBytes_;
    }

    Params p_;
    int bpl_ = 0;       // bytes per row plane
    int rowBytes_ = 0;  // bytes per slot (planes * bpl_)
    int widthPx_ = 0;
    int heightPx_ = 0;
    int drawH_ = 0;     // rows the decoder can reach: min(heightPx_, 11 in)

    int32_t *slotRow_ = nullptr;  // absolute row in slot, -1 = free
    uint8_t *store_ = nullptr;

    int32_t pageBase_ = 0;   // absolute row of current page top
    int32_t maxRow_ = 0;     // deepest row ever painted (exclusive end)
    int32_t frontier_ = 0;   // rows < frontier are final

    bool curDirty_ = false;  // any ink call this page (gs2_job dirty rule)
    bool printed_ = false;

    // Closed pages queue: absolute end row of each page.
    static const int kQueueCap = 64;
    int32_t qEnd_[kQueueCap];
    int qHead_ = 0;
    int qTail_ = 0;
    int qCount_ = 0;
    uint32_t totalClosed_ = 0;
    uint32_t droppedPages_ = 0;
    uint32_t droppedInk_ = 0;

    bool streamOpen_ = false;
    // The open (not yet closed) page has been claimed by the streamer;
    // closePage() must not queue it a second time.
    bool openStream_ = false;
    int32_t streamCursor_ = 0;  // absolute row to hand off next
    int32_t curPageEnd_ = 0;
    int32_t freedMark_ = 0;     // rows < freedMark_ had their slots released
};

#endif
