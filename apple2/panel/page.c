#include "page.h"

#include <stdio.h>
#include <string.h>

static int emit_line(char *dst, size_t cap, size_t *n, int *lines,
                     const char *text, int len) {
    size_t need = (size_t)len + (*lines ? 1u : 0u) + 1u;
    if (*n + need > cap)
        return 0;
    if (*lines)
        dst[(*n)++] = '\n';
    if (len > 0)
        memcpy(dst + *n, text, (size_t)len);
    *n += (size_t)len;
    dst[*n] = '\0';
    (*lines)++;
    return 1;
}

int iw_panel_wrap(const char *src, char *dst, size_t dstCap) {
    size_t n = 0;
    int lines = 0;
    if (!dst || dstCap == 0)
        return 0;
    dst[0] = '\0';
    if (!src)
        return 0;
    while (*src) {
        int k = 0;
        if (*src == '\r') {
            src++;
            continue;
        }
        if (*src == '\n') {
            src++;
            if (!emit_line(dst, dstCap, &n, &lines, "", 0))
                break;
            continue;
        }
        while (k < IW_PANEL_COLS && src[k] && src[k] != '\n' && src[k] != '\r')
            k++;
        if (!emit_line(dst, dstCap, &n, &lines, src, k))
            break;
        src += k;
        if (*src == '\r')
            src++;
        if (*src == '\n')
            src++;
    }
    return iw_panel_count(dst);
}

int iw_panel_count(const char *wrapped) {
    int n;
    if (!wrapped || !wrapped[0])
        return 0;
    n = 1;
    for (const char *p = wrapped; *p; p++) {
        if (*p == '\n')
            n++;
    }
    return n;
}

int iw_panel_pages(const char *wrapped) {
    int n = iw_panel_count(wrapped);
    if (n <= 0)
        return 1;
    return (n + IW_PANEL_BODY - 1) / IW_PANEL_BODY;
}

static void copy_content(const char *wrapped, int index, char *out) {
    const char *p = wrapped ? wrapped : "";
    const char *start;
    int i = 0;
    int k;
    out[0] = '\0';
    if (index < 0 || iw_panel_count(wrapped) <= index)
        return;
    while (i < index && *p) {
        if (*p == '\n')
            i++;
        p++;
    }
    start = p;
    k = 0;
    while (start[k] && start[k] != '\n' && k < IW_PANEL_COLS)
        k++;
    memcpy(out, start, (size_t)k);
    out[k] = '\0';
}

void iw_panel_title(char *out, const char *right) {
    static const char left[] = "IW-PICO SETUP";
    int pad;
    int n;
    if (!right)
        right = "";
    pad = IW_PANEL_COLS - (int)(sizeof left - 1) - (int)strlen(right);
    if (pad < 1)
        pad = 1;
    n = snprintf(out, IW_PANEL_COLS + 1, "%s%*s%s", left, pad, "", right);
    if (n < 0)
        out[0] = '\0';
}

void iw_panel_format(const char *wrapped, int page, char lines[IW_PANEL_ROWS][IW_PANEL_COLS + 1]) {
    int pages = iw_panel_pages(wrapped);
    int row;
    char right[32];
    char foot[64];
    int n;
    if (page < 1)
        page = 1;
    if (page > pages)
        page = pages;
    snprintf(right, sizeof right, "pg %d/%d", page, pages);
    iw_panel_title(lines[0], right);
    memset(lines[1], '-', IW_PANEL_COLS);
    lines[1][IW_PANEL_COLS] = '\0';
    for (row = 0; row < IW_PANEL_BODY; row++)
        copy_content(wrapped, (page - 1) * IW_PANEL_BODY + row, lines[row + 2]);
    memset(lines[2 + IW_PANEL_BODY], '-', IW_PANEL_COLS);
    lines[2 + IW_PANEL_BODY][IW_PANEL_COLS] = '\0';
    n = snprintf(foot, sizeof foot, "space next  p print  s send  0 back");
    if (n < 0)
        n = 0;
    if (n > IW_PANEL_COLS)
        n = IW_PANEL_COLS;
    memcpy(lines[IW_PANEL_ROWS - 1], foot, (size_t)n);
    lines[IW_PANEL_ROWS - 1][n] = '\0';
}
