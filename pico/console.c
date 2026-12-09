#include "console.h"

#include "net/transport.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OUT_CAP 1024

static void say(iw_console *c, const char *fmt, ...) {
    static char buf[OUT_CAP];  /* static: core 0 stack is only 2 KB */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    c->puts_msg(c->print_ctx, buf);
}

/* --- tiny helpers ------------------------------------------------------ */

static const char *skip_spaces(const char *s) {
    while (*s == ' ' || *s == '\t')
        s++;
    return s;
}

/* First token (space-delimited) -> length; *rest points past it. */
static size_t token(const char *s, const char **rest) {
    size_t n = 0;
    while (s[n] && s[n] != ' ' && s[n] != '\t')
        n++;
    *rest = skip_spaces(s + n);
    return n;
}

static bool word_is(const char *w, const char *s, size_t len) {
    return strlen(w) == len && !memcmp(w, s, len);
}

/* True when the command verb (line[0..n)) is `w`. */
#define word(w) word_is((w), line, n)

/* Rest of line, trailing blanks trimmed; "" when nothing left. */
static void rest_arg(const char *s, char *out, size_t cap) {
    s = skip_spaces(s);
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t'))
        n--;
    if (n >= cap)
        n = cap - 1;
    memcpy(out, s, n);
    out[n] = '\0';
}

/* True when `arg` is exactly one token equal to `word`. */
static bool one_word(const char *arg, const char *word) {
    size_t l = strlen(word);
    return !strncmp(arg, word, l) && (arg[l] == '\0');
}

static bool parse_u32(const char *s, size_t len, uint32_t *out) {
    if (!len || len > 10)
        return false;
    unsigned long long v = 0;
    for (size_t i = 0; i < len; i++) {
        if (!isdigit((unsigned char)s[i]))
            return false;
        v = v * 10u + (unsigned)(s[i] - '0');
        if (v > 0xFFFFFFFFull)
            return false;
    }
    *out = (uint32_t)v;
    return true;
}

/* Dotted-quad IPv4. */
static bool parse_ipv4(const char *s, size_t len, uint32_t *out) {
    char tmp[20];
    if (!len || len >= sizeof tmp)
        return false;
    memcpy(tmp, s, len);
    tmp[len] = '\0';
    uint32_t oct[4] = {0, 0, 0, 0};
    int i = 0;
    char *p = tmp;
    while (i < 4) {
        char *e = p;
        while (*e && *e != '.')
            e++;
        if (!parse_u32(p, (size_t)(e - p), &oct[i]) || oct[i] > 255)
            return false;
        i++;
        p = (*e == '.') ? e + 1 : e;
    }
    if (*p)
        return false;
    *out = oct[0] << 24 | oct[1] << 16 | oct[2] << 8 | oct[3];
    return true;
}

static void fmt_ipv4(uint32_t a, char *out, size_t cap) {
    snprintf(out, cap, "%u.%u.%u.%u", (unsigned)(a >> 24) & 0xFF,
             (unsigned)(a >> 16) & 0xFF, (unsigned)(a >> 8) & 0xFF,
             (unsigned)a & 0xFF);
}

/* One @, no spaces or controls, 1..63 characters so it fits the journal. */
static bool email_ok(const char *s) {
    size_t n = strlen(s);
    size_t i;
    int at = 0;
    if (n < 1 || n > 63)
        return false;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c <= 32 || c >= 127)
            return false;
        if (c == '@')
            at++;
    }
    return at == 1;
}

static bool uri_ok(const char *uri) {
    if (!uri[0] || strlen(uri) >= 128)
        return false;
    char host[64], path[96];
    uint16_t port;
    return iw_uri_split(uri, host, sizeof host, &port, path,
                        sizeof path) == IW_OK;
}

/* NULL on the host: the journal keeps ssid and psk, which the console
 * tests round-trip. The firmware points this at a saver that blanks
 * those two fields on the way to flash. */
static bool (*g_persist)(const iw_flash_if *, const iw_cfg *) = NULL;

void iw_console_set_persist(bool (*fn)(const iw_flash_if *, const iw_cfg *)) {
    g_persist = fn;
}

/* Commit a validated change: persist, report, re-init hook. */
static bool commit(iw_console *c, const iw_cfg *before, bool full) {
    bool stored = g_persist ? g_persist(c->flash, c->cfg)
                            : iw_cfg_save(c->flash, c->cfg);
    if (!stored) {
        *c->cfg = *before;
        say(c, "save failed: settings NOT stored");
        return false;
    }
    say(c, "ok");
    if (c->after_change)
        c->after_change(c->change_ctx, full);
    return true;
}

/* --- status ------------------------------------------------------------- */

/* One multi-line report (LF between lines, no trailing newline), shared by
 * the console `status` command and the Apple II ESC ~ S status page. */
size_t iw_console_status_text(iw_console *c, char *out, size_t cap) {
    if (!cap)
        return 0;
    out[0] = '\0';
    const iw_cfg *g = c->cfg;
    char ip[16], rb[16], dnsTail[24];
    fmt_ipv4(g->ip, ip, sizeof ip);
    dnsTail[0] = '\0';
    if (g->dns) {
        char d[16];
        fmt_ipv4(g->dns, d, sizeof d);
        snprintf(dnsTail, sizeof dnsTail, " dns %s", d);
    }
    if (g->rollback_rows)
        snprintf(rb, sizeof rb, "%u", (unsigned)g->rollback_rows);
    else
        snprintf(rb, sizeof rb, "auto");
    int n = snprintf(out, cap,
             "ssid %s\npsk %s\ncountry %s\nnet %s%s%s%s\nipp %s\n"
             "page %s  dpi %u  color %s\n"
             "autolf %s  idle %us  rollback %s",
             g->ssid[0] ? g->ssid : "(unset)", g->psk[0] ? "set" : "(unset)",
             g->country, g->ip ? "static" : "dhcp", g->ip ? " " : "",
             g->ip ? ip : "", dnsTail, g->ipp_uri[0] ? g->ipp_uri : "(unset)",
             g->page_size ? "a4" : "letter", (unsigned)g->dpi,
             g->color_mode ? "color" : "mono",
             g->auto_lf ? "on" : "off", (unsigned)g->idle_flush_s, rb);
    if (n < 0)
        return 0;
    if ((size_t)n >= cap)
        n = (int)cap - 1;
    if (c->status_extra) {
        static char extra[OUT_CAP];
        extra[0] = '\0';
        c->status_extra(c->status_ctx, extra, sizeof extra);
        if (extra[0]) {
            int m = snprintf(out + n, cap - (size_t)n, "\n%s", extra);
            if (m > 0) {
                size_t room = cap - 1 - (size_t)n;
                n += (size_t)m < room ? (size_t)m : room;
            }
        }
    }
    return (size_t)n;
}

static void show_status(iw_console *c) {
    static char buf[2 * OUT_CAP];
    iw_console_status_text(c, buf, sizeof buf);
    c->puts_msg(c->print_ctx, buf);
}

/* --- dispatch ----------------------------------------------------------- */

bool iw_console_exec(iw_console *c, const char *line) {
    iw_cfg before = *c->cfg;
    line = skip_spaces(line);
    const char *rest;
    size_t n = token(line, &rest);
    if (!n)
        return false;

    if (word("help")) {
        say(c,
            "cmds: help status ssid password country ipp net page dpi color\n"
            "      autolf idle rollback factory reboot test scan\n"
            "      join sample trace\n"
            "      report email [addr] | report send [addr]\n"
            "      ipp find <ip>   probe that printer and save its queue\n"
            "      ipp discover    list printers; saves one when none is set");
        say(c, "apple ii: PRINT CHR$(27);\"~S\" prints a status sheet");
        say(c, "apple ii: PRINT CHR$(27);\"~P\" opens the control panel");
        return false;
    }
    if (word("status")) {
        show_status(c);
        return false;
    }
    if (word("ssid")) {
        char arg[40];
        rest_arg(rest, arg, sizeof arg);
        if (!arg[0]) {
            say(c, "ssid %s", c->cfg->ssid[0] ? c->cfg->ssid : "(unset)");
            return false;
        }
        if (strlen(arg) > 32) {
            say(c, "invalid: ssid must be <= 32 chars");
            return false;
        }
        snprintf(c->cfg->ssid, sizeof c->cfg->ssid, "%s",
                 strcmp(arg, "clear") ? arg : "");
        return commit(c, &before, false);
    }
    if (word("password") || word("psk")) {
        char arg[72];
        rest_arg(rest, arg, sizeof arg);
        if (!arg[0]) {
            say(c, "psk %s", c->cfg->psk[0] ? "set" : "(unset)");
            return false;
        }
        if (!strcmp(arg, "clear")) {
            c->cfg->psk[0] = '\0';
            return commit(c, &before, false);
        }
        size_t l = strlen(arg);
        if (l < 8 || l > 63) {
            say(c, "invalid: passphrase must be 8..63 chars");
            return false;
        }
        snprintf(c->cfg->psk, sizeof c->cfg->psk, "%s", arg);
        return commit(c, &before, false);
    }
    if (word("country")) {
        char arg[8];
        rest_arg(rest, arg, sizeof arg);
        if (strlen(arg) != 2 || !isalpha((unsigned char)arg[0]) ||
            !isalpha((unsigned char)arg[1])) {
            say(c, "invalid: country is a 2-letter ISO code");
            return false;
        }
        c->cfg->country[0] = (char)toupper((unsigned char)arg[0]);
        c->cfg->country[1] = (char)toupper((unsigned char)arg[1]);
        c->cfg->country[2] = '\0';
        return commit(c, &before, false);
    }
    if (word("ipp")) {
        const char *r2;
        size_t n2 = token(rest, &r2);
        if (n2 == 4 && !memcmp(rest, "find", 4)) {
            const char *r3;
            size_t n3 = token(r2, &r3);
            uint32_t ip;
            if (!parse_ipv4(r2, n3, &ip) || *skip_spaces(r3)) {
                say(c, "usage: ipp find <ipv4>");
                return false;
            }
            if (!c->find) {
                say(c, "ipp find: not available in this build");
                return false;
            }
            char ipstr[16];
            fmt_ipv4(ip, ipstr, sizeof ipstr);
            /* Static: this runs on the 2 KB core-0 stack, under TLS. */
            static char uri[128];
            uri[0] = '\0';
            static char out[512];
            out[0] = '\0';
            bool ok = c->find(c->find_ctx, ipstr, uri, sizeof uri, out,
                              sizeof out);
            if (out[0])
                say(c, "%s", out);
            if (!ok)
                return false;
            if (!uri_ok(uri)) {
                say(c, "find: printer URI does not fit");
                return false;
            }
            snprintf(c->cfg->ipp_uri, sizeof c->cfg->ipp_uri, "%s", uri);
            return commit(c, &before, false);
        }
        if (n2 == 8 && !memcmp(rest, "discover", 8)) {
            const char *r3;
            size_t n3 = token(r2, &r3);
            char which[8];
            size_t i;
            if (*skip_spaces(r3) || n3 >= sizeof which) {
                say(c, "usage: ipp discover [n]");
                return false;
            }
            which[0] = '\0';
            if (n3) {
                memcpy(which, r2, n3);
                which[n3] = '\0';
                for (i = 0; i < n3; i++) {
                    if (which[i] < '0' || which[i] > '9' || which[0] == '0') {
                        say(c, "usage: ipp discover [n]");
                        return false;
                    }
                }
            }
            if (!c->discover) {
                say(c, "ipp discover: not available in this build");
                return false;
            }
            /* Static: this runs on the 2 KB core-0 stack, under mDNS/TLS. */
            static char uri[128];
            uri[0] = '\0';
            static char out[512];
            out[0] = '\0';
            bool ok = c->discover(c->discover_ctx, which, uri, sizeof uri,
                                  out, sizeof out);
            if (out[0])
                say(c, "%s", out);
            if (!ok)
                return false;
            if (!uri_ok(uri)) {
                say(c, "discover: printer URI does not fit");
                return false;
            }
            snprintf(c->cfg->ipp_uri, sizeof c->cfg->ipp_uri, "%s", uri);
            return commit(c, &before, false);
        }
        char arg[160];
        rest_arg(rest, arg, sizeof arg);
        if (!arg[0]) {
            say(c, "ipp %s", c->cfg->ipp_uri[0] ? c->cfg->ipp_uri : "(unset)");
            return false;
        }
        if (!strcmp(arg, "clear")) {
            c->cfg->ipp_uri[0] = '\0';
            return commit(c, &before, false);
        }
        if (!uri_ok(arg)) {
            say(c, "invalid: need ipp[s]://host[:port][/path]");
            return false;
        }
        snprintf(c->cfg->ipp_uri, sizeof c->cfg->ipp_uri, "%s", arg);
        return commit(c, &before, false);
    }
    if (word("net")) {
        const char *r2;
        size_t n2 = token(rest, &r2);
        if (!n2) {
            char ip[16], gw[16], mk[16], dns[16];
            fmt_ipv4(c->cfg->ip, ip, sizeof ip);
            fmt_ipv4(c->cfg->gw, gw, sizeof gw);
            fmt_ipv4(c->cfg->netmask, mk, sizeof mk);
            if (c->cfg->dns)
                fmt_ipv4(c->cfg->dns, dns, sizeof dns);
            else
                snprintf(dns, sizeof dns, "%s",
                         c->cfg->ip ? "(gateway)" : "(dhcp)");
            say(c, "net %s%s%s gw %s mask %s dns %s",
                c->cfg->ip ? "static" : "dhcp", c->cfg->ip ? " " : "",
                c->cfg->ip ? ip : "", gw, mk, dns);
            return false;
        }
        char mode[8];
        memcpy(mode, rest, n2 < sizeof mode ? n2 : sizeof mode - 1);
        mode[n2 < sizeof mode ? n2 : sizeof mode - 1] = '\0';
        if (!strcmp(mode, "dhcp")) {
            c->cfg->ip = c->cfg->gw = c->cfg->netmask = 0;
            return commit(c, &before, true);
        }
        if (!strcmp(mode, "static")) {
            const char *r3, *r4, *r5;
            size_t n3 = token(r2, &r3);
            size_t n4 = token(r3, &r4);
            size_t n5 = token(r4, &r5);
            uint32_t ip, gw, mk;
            if (!parse_ipv4(r2, n3, &ip) || !parse_ipv4(r3, n4, &gw) ||
                !parse_ipv4(r4, n5, &mk) || *skip_spaces(r5)) {
                say(c, "usage: net static <ip> <gw> <mask>");
                return false;
            }
            c->cfg->ip = ip;
            c->cfg->gw = gw;
            c->cfg->netmask = mk;
            return commit(c, &before, true);
        }
        if (!strcmp(mode, "dns")) {
            const char *r3;
            size_t n3 = token(r2, &r3);
            if (!n3) {  /* `net dns` alone: report */
                char d[16];
                if (c->cfg->dns)
                    fmt_ipv4(c->cfg->dns, d, sizeof d);
                else
                    snprintf(d, sizeof d, "%s",
                             c->cfg->ip ? "(gateway)" : "(dhcp)");
                say(c, "net dns %s", d);
                return false;
            }
            if (n3 == 5 && !memcmp(r2, "clear", 5)) {
                if (*skip_spaces(r3)) {
                    say(c, "usage: net dns <ipv4> | net dns clear");
                    return false;
                }
                c->cfg->dns = 0;
                return commit(c, &before, false);
            }
            uint32_t d;
            if (!parse_ipv4(r2, n3, &d) || *skip_spaces(r3)) {
                say(c, "usage: net dns <ipv4> | net dns clear");
                return false;
            }
            c->cfg->dns = d;
            /* No radio rejoin: the firmware re-applies the resolver from
             * cfg on the network tick (net_apply_dns in main.cpp). */
            return commit(c, &before, false);
        }
        say(c, "usage: net dhcp | net static <ip> <gw> <mask> |\n"
               "       net dns <ipv4> | net dns clear");
        return false;
    }
    if (word("page")) {
        char arg[16];
        rest_arg(rest, arg, sizeof arg);
        if (one_word(arg, "letter") || one_word(arg, "a4")) {
            c->cfg->page_size = one_word(arg, "a4") ? 1 : 0;
            return commit(c, &before, true);
        }
        say(c, "usage: page letter | page a4");
        return false;
    }
    if (word("dpi")) {
        const char *r2;
        size_t n2 = token(rest, &r2);
        uint32_t v;
        if (!parse_u32(rest, n2, &v) || v < 72 || v > 1440 ||
            *skip_spaces(r2)) {
            say(c, "invalid: dpi must be 72..1440 (300 recommended)");
            return false;
        }
        c->cfg->dpi = (uint16_t)v;
        return commit(c, &before, true);
    }
    if (word("color")) {
        char arg[8];
        rest_arg(rest, arg, sizeof arg);
        if (one_word(arg, "mono") || one_word(arg, "color")) {
            /* One choice sets the ribbon tracking and the raster. */
            iw_cfg_set_color_mode(c->cfg, one_word(arg, "color") ? 1 : 0);
            return commit(c, &before, true);
        }
        say(c, "usage: color mono | color color");
        return false;
    }
    if (word("autolf")) {
        char arg[4];
        rest_arg(rest, arg, sizeof arg);
        if (one_word(arg, "on") || one_word(arg, "off")) {
            c->cfg->auto_lf = one_word(arg, "on") ? 1 : 0;
            return commit(c, &before, false);
        }
        say(c, "usage: autolf on | off");
        return false;
    }
    if (word("idle")) {
        const char *r2;
        size_t n2 = token(rest, &r2);
        uint32_t v;
        if (!parse_u32(rest, n2, &v) || v > 3600 || *skip_spaces(r2)) {
            say(c, "invalid: idle is 0..3600 seconds (0 = never)");
            return false;
        }
        c->cfg->idle_flush_s = (uint16_t)v;
        return commit(c, &before, false);
    }
    if (word("rollback")) {
        const char *r2;
        size_t n2 = token(rest, &r2);
        uint32_t v;
        if (!parse_u32(rest, n2, &v) || v > 2048 || *skip_spaces(r2)) {
            say(c, "invalid: rollback is 0..2048 rows (0 = auto)");
            return false;
        }
        c->cfg->rollback_rows = (uint16_t)v;
        return commit(c, &before, true);
    }
    if (word("factory")) {
        iw_cfg_factory(c->flash);
        iw_cfg_default(c->cfg);
        say(c, "factory defaults restored");
        if (c->after_change)
            c->after_change(c->change_ctx, true);
        return true;
    }
    if (word("reboot")) {
        say(c, "rebooting...");
        if (c->reboot)
            c->reboot(c->reboot_ctx);
        return false;
    }
    if (word("test") || word("sample")) {
        bool isTest = line[0] == 't' || line[0] == 'T';
        bool (*fn)(void *, char *, size_t) = isTest ? c->probe : c->sample;
        void *fnctx = isTest ? c->probe_ctx : c->sample_ctx;
        if (!fn) {
            say(c, "%.*s: not available in this build", (int)n, line);
            return false;
        }
        char out[192];
        out[0] = '\0';
        bool ok = fn(fnctx, out, sizeof out);
        if (out[0]) say(c, "%s", out);
        else say(c, ok ? "ok" : "failed");
        return false;
    }
    if (word("trace")) {
        if (!c->trace) {
            say(c, "trace: not available in this build");
            return false;
        }
        char arg[16];
        rest_arg(rest, arg, sizeof arg);
        c->trace(c->trace_ctx, arg);
        return false;
    }
    if (word("scan")) {
        if (!c->scan) {
            say(c, "scan: not available in this build");
            return false;
        }
        char out[384];
        out[0] = '\0';
        bool ok = c->scan(c->scan_ctx, out, sizeof out);
        if (out[0]) say(c, "%s", out);
        else say(c, ok ? "ok" : "failed");
        return false;
    }
    if (word("report")) {
        const char *r2;
        size_t n2 = token(rest, &r2);
        if (n2 == 5 && !memcmp(rest, "email", 5)) {
            char arg[80];
            rest_arg(r2, arg, sizeof arg);
            if (!arg[0]) {
                say(c, "email %s",
                    c->cfg->report_email[0] ? c->cfg->report_email : "(unset)");
                return false;
            }
            if (!email_ok(arg)) {
                say(c, "invalid: email needs one @ and no spaces");
                return false;
            }
            memcpy(c->cfg->report_email, arg, strlen(arg) + 1);
            return commit(c, &before, false);
        }
        if (n2 == 4 && !memcmp(rest, "send", 4)) {
            char arg[80];
            bool stored = false;
            rest_arg(r2, arg, sizeof arg);
            if (arg[0]) {
                if (!email_ok(arg)) {
                    say(c, "invalid: email needs one @ and no spaces");
                    return false;
                }
                memcpy(c->cfg->report_email, arg, strlen(arg) + 1);
                if (!commit(c, &before, false))
                    return false;
                stored = true;
            }
            if (!c->cfg->report_email[0]) {
                say(c, "set an email first");
                return false;
            }
            if (!c->report_send) {
                say(c, "report send: not available in this build");
                return stored;
            }
            /* Static: the send hook blocks in TLS on the 2 KB stack. */
            static char out[160];
            out[0] = '\0';
            c->report_send(c->report_ctx, out, sizeof out);
            if (out[0])
                say(c, "%s", out);
            else
                say(c, "send failed");
            return stored;
        }
        say(c, "usage: report email [addr] | report send [addr]");
        return false;
    }
    if (word("join")) {
        if (!c->join) {
            say(c, "join: not available in this build");
            return false;
        }
        char arg[16];
        rest_arg(rest, arg, sizeof arg);
        char out[192];
        out[0] = '\0';
        bool ok = c->join(c->join_ctx, arg, out, sizeof out);
        if (out[0]) say(c, "%s", out);
        else say(c, ok ? "ok" : "failed");
        return false;
    }
    say(c, "unknown command (try 'help')");
    return false;
}
