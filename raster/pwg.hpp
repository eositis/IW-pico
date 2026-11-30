#ifndef IW_PWG_HPP
#define IW_PWG_HPP

#include <cstddef>
#include <cstdint>

// Writer for the PWG 5102.4 raster format exactly as CUPS emits it with
// CUPS_RASTER_WRITE_PWG: a 4-byte stream sync word once per stream, then one
// 1796-octet network-byte-order cups_page_header2_t per page followed by
// PackBits-compressed rows with a row-repeat count byte prefix.
//
// The byte layout mirrors cups_raster_write() and _cupsRasterWriteHeader2()
// from CUPS 2.4 raster-stream.c so any IPP printer that accepts
// image/pwg-raster accepts our bytes.
namespace pwg {

constexpr int kHeaderLen = 1796;

struct PageGeom {
    int dpi;                // hardware resolution, square pixels
    int widthPx;            // bitmap width in pixels
    int heightPx;           // bitmap height in pixels
    int widthPt;            // page size, PostScript points (612 for letter)
    int heightPt;           // (792 for letter)
    bool color;             // true = srgb24, false = sgray_8
    const char *mediaName;  // PWG media id, e.g. "na_letter_8.5x11in"
};

// Stream sync word 0x52615332 ("RaS2"), written once at stream open.
void putSync(uint8_t out[4]);

// Build one page header (bytes exactly as a CUPS PWG writer would emit).
// Returns kHeaderLen.
int buildPageHeader(uint8_t out[kHeaderLen], const PageGeom &g);

class RowEncoder {
public:
    struct Sink {
        virtual ~Sink() = default;
        // Returns false on transport failure; the encoder stays put.
        virtual bool write(const uint8_t *data, size_t len) = 0;
    };

    // scratch: >= scratchBytes(bytesPerLine) writable bytes owned by caller.
    // The encoder carves it into an encode buffer (worst case 2*bpl+8) and a
    // previous-row buffer (bpl).
    static size_t scratchBytes(int bytesPerLine) {
        return static_cast<size_t>(bytesPerLine) * 3 + 16;
    }

    bool begin(Sink *sink, int bytesPerLine, int bpp, uint8_t *scratch);

    // Feed one row of pixel data (bytesPerLine bytes). Identical consecutive
    // rows are collapsed into a repeat run; call flush() after the last row.
    bool row(const uint8_t *pixels);

    // Emit any buffered row run. Must be called before starting a new page.
    bool flush();

    bool active() const { return have_; }

private:
    bool flushPending();
    size_t encodePending();  // returns encoded length into scratch_

    Sink *sink_ = nullptr;
    uint8_t *scratch_ = nullptr;
    uint8_t *prev_ = nullptr;   // sits after the encoded scratch area
    int bpl_ = 0;
    int bpp_ = 1;
    unsigned count_ = 0;        // repeat run length, 1..256
    bool have_ = false;
};

}  // namespace pwg

#endif
