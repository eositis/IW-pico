/* 40-column pages for the on-card control panel.
 *
 * The firmware fills one page and the Apple II prints it. A host test
 * checks the same split, so the footer a photograph shows is the footer
 * the test asserts.
 */
#ifndef IW_PANEL_PAGE_H
#define IW_PANEL_PAGE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IW_PANEL_COLS 40
#define IW_PANEL_BODY 20
#define IW_PANEL_ROWS 24

/* Wrap src at 40 columns and at newlines into dst. Lines are separated
 * by '\n' with no trailing newline. Returns the line count. */
int iw_panel_wrap(const char *src, char *dst, size_t dstCap);

/* Line count of a buffer produced by iw_panel_wrap. */
int iw_panel_count(const char *wrapped);

/* How many 20-line pages `wrapped` needs. Empty text is one page. */
int iw_panel_pages(const char *wrapped);

/* "IW-PICO SETUP" on the left. `right` is padded so it ends in column 40.
 * out holds IW_PANEL_COLS + 1 bytes. */
void iw_panel_title(char *out, const char *right);

/* page is 1-based and clamped. lines[0] is the title (page number on
 * the right), lines[1] and lines[22] are forty dashes, lines[2..21] are
 * content, lines[23] is "space next  p print  s send  0 back". */
void iw_panel_format(const char *wrapped, int page, char lines[IW_PANEL_ROWS][IW_PANEL_COLS + 1]);

#ifdef __cplusplus
}
#endif

#endif
