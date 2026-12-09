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
#define IW_PANEL_BODY 22
#define IW_PANEL_ROWS 24

/* Wrap src at 40 columns and at newlines into dst. Lines are separated
 * by '\n' with no trailing newline. Returns the line count. */
int iw_panel_wrap(const char *src, char *dst, size_t dstCap);

/* Line count of a buffer produced by iw_panel_wrap. */
int iw_panel_count(const char *wrapped);

/* How many 22-line pages `wrapped` needs. Empty text is one page. */
int iw_panel_pages(const char *wrapped);

/* page is 1-based and clamped. lines[0..21] are content, lines[22] is
 * forty dashes, lines[23] is "pg n/m  SP next  P print  S send  B". */
void iw_panel_format(const char *wrapped, int page, char lines[IW_PANEL_ROWS][IW_PANEL_COLS + 1]);

#ifdef __cplusplus
}
#endif

#endif
