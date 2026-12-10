/* Paging for the on-card diagnostic screens. */
#include "apple2/panel/page.h"

#include <cstdio>
#include <cstring>
#include <string>

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                  \
        }                                                                 \
    } while (0)

static std::string repeat_line(const char *text, int n) {
    std::string s;
    for (int i = 0; i < n; i++) {
        if (i)
            s += '\n';
        s += text;
        char num[8];
        snprintf(num, sizeof num, "%02d", i);
        s += num;
    }
    return s;
}

int main() {
    char wrapped[2048];
    char page[IW_PANEL_ROWS][IW_PANEL_COLS + 1];
    char forty[41];
    char src[64];

    memset(forty, 'A', 40);
    forty[40] = '\0';
    snprintf(src, sizeof src, "%sB", forty);
    CHECK(iw_panel_wrap(src, wrapped, sizeof wrapped) == 2);
    CHECK(strcmp(wrapped, (std::string(forty) + "\nB").c_str()) == 0);

    CHECK(iw_panel_wrap(forty, wrapped, sizeof wrapped) == 1);
    CHECK(strcmp(wrapped, forty) == 0);

    std::string body = repeat_line("L", 23);
    CHECK(iw_panel_wrap(body.c_str(), wrapped, sizeof wrapped) == 23);
    CHECK(iw_panel_pages(wrapped) == 2);
    iw_panel_format(wrapped, 1, page);
    CHECK(strlen(page[0]) == IW_PANEL_COLS);
    CHECK(std::strncmp(page[0], "IW-PICO SETUP", 13) == 0);
    CHECK(std::strcmp(page[0] + (IW_PANEL_COLS - 6), "pg 1/2") == 0);
    CHECK(strcmp(page[1], "----------------------------------------") == 0);
    CHECK(strcmp(page[2], "L00") == 0);
    CHECK(strcmp(page[21], "L19") == 0);
    CHECK(strcmp(page[22], "----------------------------------------") == 0);
    CHECK(strcmp(page[23], "space next  p print  s send  0 back") == 0);
    CHECK(strlen(page[23]) <= IW_PANEL_COLS);
    iw_panel_format(wrapped, 2, page);
    CHECK(std::strcmp(page[0] + (IW_PANEL_COLS - 6), "pg 2/2") == 0);
    CHECK(strcmp(page[2], "L20") == 0);
    CHECK(strcmp(page[3], "L21") == 0);
    CHECK(strcmp(page[4], "L22") == 0);
    CHECK(page[5][0] == '\0');
    CHECK(std::strstr(page[23], "space next") != nullptr);
    CHECK(std::strstr(page[23], "p print") != nullptr);
    CHECK(std::strstr(page[23], "s send") != nullptr);
    CHECK(std::strstr(page[23], "0 back") != nullptr);

    iw_panel_format(wrapped, 9, page);
    CHECK(std::strcmp(page[0] + (IW_PANEL_COLS - 6), "pg 2/2") == 0);

    CHECK(iw_panel_wrap("", wrapped, sizeof wrapped) == 0);
    CHECK(iw_panel_pages("") == 1);
    iw_panel_format("", 1, page);
    CHECK(page[2][0] == '\0');
    CHECK(std::strcmp(page[0] + (IW_PANEL_COLS - 6), "pg 1/1") == 0);
    CHECK(strcmp(page[23], "space next  p print  s send  0 back") == 0);

    std::string many = repeat_line("L", IW_PANEL_BODY * 12);
    CHECK(iw_panel_wrap(many.c_str(), wrapped, sizeof wrapped) == IW_PANEL_BODY * 12);
    iw_panel_format(wrapped, 12, page);
    CHECK(std::strcmp(page[0] + (IW_PANEL_COLS - 8), "pg 12/12") == 0);
    CHECK(strcmp(page[2], "L220") == 0);
    CHECK(strcmp(page[23], "space next  p print  s send  0 back") == 0);
    CHECK(strlen(page[23]) <= IW_PANEL_COLS);

    CHECK(iw_panel_wrap("a\n\nb", wrapped, sizeof wrapped) == 3);

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("panel_page ok\n");
    return 0;
}
