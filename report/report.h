/* Schema-1 diagnostic report. Host-testable; the firmware POSTs the
 * bytes this builds. There is no passphrase field. */
#ifndef IW_REPORT_H
#define IW_REPORT_H

#include <stdbool.h>
#include <stddef.h>

#include "net/http_ipp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Trace text longer than this is cut before it is escaped. */
#define IW_REPORT_TRACE_MAX 4096

typedef struct iw_report {
    const char *email;
    unsigned build;
    const char *git;
    const char *built;          /* build date string */
    unsigned long long uptime_s;
    const char *net_state;      /* "off", "joining", "no ip", "up" */
    const char *ip;             /* empty or a dotted address, no leading space */
    const char *dns;
    const char *ssid;
    const char *country;
    const char *ipp_uri;
    const char *page;           /* "letter" or "a4" */
    unsigned dpi;
    const char *color;          /* "color" or "mono" */
    int autolf;                 /* nonzero = true */
    unsigned idle_s;
    unsigned jobs_sent;
    unsigned jobs_failed;
    unsigned http_status;
    unsigned ipp_status;
    unsigned long drop_pages;
    unsigned long drop_ink;
    unsigned long ssc_wr;
    unsigned long ssc_rd;
    unsigned long ssc_ov;
    unsigned long ssc_rst;
    unsigned ssc_cmd;
    unsigned ssc_ctl;
    const iw_ipp_attrs *printer; /* NULL -> "printer":null */
    const char *trace;           /* NULL or "" omits the field */
} iw_report;

/* One JSON object, no trailing newline. Returns the length, or 0 when
 * the object does not fit (out is then empty if cap > 0). */
size_t iw_report_json(const iw_report *in, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
