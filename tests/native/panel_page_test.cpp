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
    CHECK(strcmp(page[0], "L00") == 0);
    CHECK(strcmp(page[21], "L21") == 0);
    CHECK(strcmp(page[22], "----------------------------------------") == 0);
    CHECK(strcmp(page[23], "pg 1/2  SP next  P print  S send  B") == 0);
    CHECK(strlen(page[23]) <= IW_PANEL_COLS);
    iw_panel_format(wrapped, 2, page);
    CHECK(strcmp(page[0], "L22") == 0);
    CHECK(page[1][0] == '\0');
    CHECK(std::strstr(page[23], "pg 2/2") == page[23]);
    CHECK(std::strstr(page[23], "SP next") != nullptr);
    CHECK(std::strstr(page[23], "P print") != nullptr);
    CHECK(std::strstr(page[23], "S send") != nullptr);

    iw_panel_format(wrapped, 9, page);
    CHECK(std::strstr(page[23], "pg 2/2") == page[23]);

    CHECK(iw_panel_wrap("", wrapped, sizeof wrapped) == 0);
    CHECK(iw_panel_pages("") == 1);
    iw_panel_format("", 1, page);
    CHECK(page[0][0] == '\0');
    CHECK(strcmp(page[23], "pg 1/1  SP next  P print  S send  B") == 0);

    std::string many = repeat_line("L", 22 * 12);
    CHECK(iw_panel_wrap(many.c_str(), wrapped, sizeof wrapped) == 22 * 12);
    iw_panel_format(wrapped, 12, page);
    CHECK(strcmp(page[23], "pg 12/12  SP next  P print  S send  B") == 0);
    CHECK(strlen(page[23]) <= IW_PANEL_COLS);

    CHECK(iw_panel_wrap("a\n\nb", wrapped, sizeof wrapped) == 3);

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("panel_page ok\n");
    return 0;
}
