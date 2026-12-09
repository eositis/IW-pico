#include "report/report.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    char *p;
    size_t n;
    size_t cap;
    int err;
    int comma;
} Js;

static void jraw(Js *j, const char *s) {
    size_t k = strlen(s);
    if (j->err)
        return;
    if (j->n + k + 1 > j->cap) {
        j->err = 1;
        return;
    }
    memcpy(j->p + j->n, s, k);
    j->n += k;
    j->p[j->n] = '\0';
}

static void jch(Js *j, char c) {
    char b[2];
    b[0] = c;
    b[1] = '\0';
    jraw(j, b);
}

static void jcomma(Js *j) {
    if (j->comma)
        jch(j, ',');
    j->comma = 1;
}

/* At most `max` source bytes; max == (size_t)-1 means to the NUL. */
static void jstrn(Js *j, const char *s, size_t max) {
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    jch(j, '"');
    for (; *p && max; p++, max--) {
        if (*p == '"' || *p == '\\') {
            jch(j, '\\');
            jch(j, (char)*p);
        } else if (*p == '\n') {
            jraw(j, "\\n");
        } else if (*p == '\r') {
            jraw(j, "\\r");
        } else if (*p == '\t') {
            jraw(j, "\\t");
        } else if (*p < 0x20) {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", *p);
            jraw(j, b);
        } else {
            jch(j, (char)*p);
        }
    }
    jch(j, '"');
}

static void jstr(Js *j, const char *s) { jstrn(j, s, (size_t)-1); }

static void jkey(Js *j, const char *key) {
    jcomma(j);
    jch(j, '"');
    jraw(j, key);
    jraw(j, "\":");
}

static void jkeystr(Js *j, const char *key, const char *val) {
    jkey(j, key);
    jstr(j, val);
}

static void jkeyu(Js *j, const char *key, unsigned long v) {
    char b[24];
    jkey(j, key);
    snprintf(b, sizeof b, "%lu", v);
    jraw(j, b);
}

static void jkeyi(Js *j, const char *key, long v) {
    char b[24];
    jkey(j, key);
    snprintf(b, sizeof b, "%ld", v);
    jraw(j, b);
}

static void jkeyull(Js *j, const char *key, unsigned long long v) {
    char b[32];
    jkey(j, key);
    snprintf(b, sizeof b, "%llu", v);
    jraw(j, b);
}

static void jkeybool(Js *j, const char *key, int v) {
    jkey(j, key);
    jraw(j, v ? "true" : "false");
}

/* Open a nested object as the value of key. Returns the parent's comma
 * flag so jobj_close can restore it. */
static int jobj_open(Js *j, const char *key) {
    int saved;
    jkey(j, key);
    saved = j->comma;
    jch(j, '{');
    j->comma = 0;
    return saved;
}

static void jobj_close(Js *j, int saved) {
    jch(j, '}');
    j->comma = saved;
}

static void jprinter(Js *j, const iw_ipp_attrs *a) {
    int saved;
    int i;
    if (!a) {
        jkey(j, "printer");
        jraw(j, "null");
        return;
    }
    saved = jobj_open(j, "printer");
    jkey(j, "uri");
    jch(j, '[');
    for (i = 0; i < a->nuri && i < IW_IPP_URI_MAX; i++) {
        if (i)
            jch(j, ',');
        jstr(j, a->uri[i]);
    }
    jch(j, ']');
    jkeystr(j, "model", a->model);
    jkeystr(j, "name", a->name);
    jkeystr(j, "info", a->info);
    jkeystr(j, "device_id", a->device_id);
    jkeystr(j, "uuid", a->uuid);
    jkeystr(j, "dns_sd", a->dns_sd);
    jkeystr(j, "firmware_name", a->fw_name);
    jkeystr(j, "firmware_version", a->fw_version);
    jkeystr(j, "media_ready", a->media_ready);
    jkeystr(j, "media_default", a->media_default);
    jkeystr(j, "media_supported", a->media_supported);
    jkeystr(j, "formats", a->formats);
    jkeystr(j, "format_preferred", a->format_preferred);
    jkeystr(j, "pwg", a->pwg);
    jkeystr(j, "pwg_res", a->pwg_res);
    jkeystr(j, "ipp_versions", a->ipp_versions);
    jkeystr(j, "ipp_features", a->ipp_features);
    jkeystr(j, "security", a->security);
    jkeystr(j, "auth", a->auth);
    jkeystr(j, "color_modes", a->color_modes);
    jkeystr(j, "color_default", a->color_default);
    jkeystr(j, "sides", a->sides);
    jkeystr(j, "compression", a->compression);
    jkeystr(j, "pdf_versions", a->pdf_versions);
    jkeystr(j, "operations", a->operations);
    jkeystr(j, "state_reasons", a->state_reasons);
    jkeystr(j, "charset", a->charset);
    jkeystr(j, "language", a->language);
    jkeystr(j, "kind", a->kind);
    jkeyi(j, "state", a->state);
    jkeyi(j, "accepting", a->accepting);
    jkeyi(j, "color", a->color);
    jkeyi(j, "ppm", a->ppm);
    jkeyi(j, "ppm_color", a->ppm_color);
    jobj_close(j, saved);
}

size_t iw_report_json(const iw_report *in, char *out, size_t cap) {
    Js j;
    int saved;
    const char *trace;
    size_t tlen;
    if (!out || cap == 0)
        return 0;
    out[0] = '\0';
    if (!in) {
        return 0;
    }
    j.p = out;
    j.n = 0;
    j.cap = cap;
    j.err = 0;
    j.comma = 0;
    jch(&j, '{');
    jkeyu(&j, "schema", 1);
    jkeystr(&j, "email", in->email);
    jkeyu(&j, "build", in->build);
    jkeystr(&j, "git", in->git);
    jkeystr(&j, "built", in->built);
    jkeyull(&j, "uptime_s", in->uptime_s);

    saved = jobj_open(&j, "net");
    jkeystr(&j, "state", in->net_state);
    jkeystr(&j, "ip", in->ip);
    jkeystr(&j, "dns", in->dns);
    jobj_close(&j, saved);

    saved = jobj_open(&j, "config");
    jkeystr(&j, "ssid", in->ssid);
    jkeystr(&j, "country", in->country);
    jkeystr(&j, "ipp_uri", in->ipp_uri);
    jkeystr(&j, "page", in->page);
    jkeyu(&j, "dpi", in->dpi);
    jkeystr(&j, "color", in->color);
    jkeybool(&j, "autolf", in->autolf);
    jkeyu(&j, "idle_s", in->idle_s);
    jobj_close(&j, saved);

    saved = jobj_open(&j, "jobs");
    jkeyu(&j, "sent", in->jobs_sent);
    jkeyu(&j, "failed", in->jobs_failed);
    jkeyu(&j, "http", in->http_status);
    jkeyu(&j, "ipp", in->ipp_status);
    jkeyu(&j, "drop_pages", in->drop_pages);
    jkeyu(&j, "drop_ink", in->drop_ink);
    jobj_close(&j, saved);

    saved = jobj_open(&j, "ssc");
    jkeyu(&j, "wr", in->ssc_wr);
    jkeyu(&j, "rd", in->ssc_rd);
    jkeyu(&j, "ov", in->ssc_ov);
    jkeyu(&j, "rst", in->ssc_rst);
    jkeyu(&j, "cmd", in->ssc_cmd);
    jkeyu(&j, "ctl", in->ssc_ctl);
    jobj_close(&j, saved);

    jprinter(&j, in->printer);

    trace = in->trace;
    if (trace && trace[0]) {
        tlen = strlen(trace);
        if (tlen > IW_REPORT_TRACE_MAX)
            tlen = IW_REPORT_TRACE_MAX;
        /* Escape at most the cap straight from the source; no copy. */
        jkey(&j, "trace");
        jstrn(&j, trace, tlen);
    }
    jch(&j, '}');
    if (j.err) {
        out[0] = '\0';
        return 0;
    }
    return j.n;
}
