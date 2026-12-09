#ifndef IW_NET_HTTP_IPP_H
#define IW_NET_HTTP_IPP_H

#include <stddef.h>
#include <stdint.h>

#include "net/transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * IPP/1.1 Print-Job request built with RFC 8010 encoding, wrapped in an
 * HTTP/1.1 POST whose body is Transfer-Encoding: chunked (the raster
 * document follows the IPP attribute section in the same chunked stream;
 * one Print-Job = exactly one page, so the RaS2 sync byte appears once
 * per request body, as CUPS pwg-rasterfilter expects).
 */

/* Max bytes emitted by iw_ipp_build_request (attrs are fixed). */
#define IW_IPP_REQ_MAX 512

typedef struct {
    const char *printer_uri;   /* full ipp:// URI for the printer-uri attr */
    const char *requesting_user; /* NULL -> "guest" */
    const char *job_name;      /* NULL -> "iw-pico" */
    uint16_t request_id;
} iw_ipp_params;

/*
 * Writes the complete "HTTP head + IPP operation + operation attributes +
 * end-of-attributes(0x03)" prefix into buf and returns its length (the
 * HTTP head part ends at the first CRLFCRLF inside the buffer; chunk
 * framing of the IPP body is applied by the job stream). Returns 0 on
 * overflow/bad params.
 */
size_t iw_ipp_build_request(char *buf, size_t cap, const char *path,
                            const char *host, uint16_t port,
                            const iw_ipp_params *p);

/*
 * Incremental HTTP response parser (the response to our POST arrives on
 * the same socket after the request finished). Drive it one byte at a
 * time; it recognizes the status code, Content-Length and chunked bodies
 * and flags when the response is fully consumed.
 */
typedef struct iw_http_resp {
    uint16_t status;
    unsigned chunked : 1;
    unsigned close : 1;        /* Connection: close seen */
    unsigned complete : 1;
    unsigned ok : 1;         /* status in 200..299 (valid once complete) */
    uint16_t ippStatus;      /* IPP operation-status from the body once
                              * complete; 0 = successful-ok or no body.
                              * HTTP 200 + non-zero 0x04xx/0x05xx means
                              * the printer rejected the job anyway. */
    uint8_t bodySeen;        /* internal: counter over first body bytes */
    uint8_t state;           /* parser state, opaque */
    uint8_t aux;             /* per-state sub-progress */
    uint32_t left;           /* body/chunk bytes remaining */
    char line[24];           /* lowercase header-name accumulation */
    uint8_t lineLen;
    int32_t value;           /* parsed number (status digits, CL, chunk size) */
    /* Optional IPP payload capture. NULL (the job stream) discards bytes.
     * `ipp find` points this at a 2048-byte buffer. Chunk framing is not
     * stored; only the IPP bytes are. */
    uint8_t *capture;
    uint16_t captureMax;
    uint16_t captureLen;
} iw_http_resp;

void iw_http_resp_init(iw_http_resp *r);

/* Feed one response byte. IW_EPROTO on malformed framing. When
 * r->complete == 1, the response ended; r->ok says whether the status
 * code was 2xx. */
iw_err iw_http_resp_byte(iw_http_resp *r, uint8_t b);

/* How many printer-uri-supported values `ipp find` keeps. */
#define IW_IPP_URI_MAX 4
/* Payload cap for one Get-Printer-Attributes body. A full identity
 * and capability reply does not fit in 2 KB. */
#define IW_IPP_CAPTURE_MAX 8192

/* Last Get-Printer-Attributes reply worth keeping for diagnostics and
 * for a later phone-home report. Strings are NUL-terminated and joined
 * with ", " when the printer sent more than one value. Missing text
 * stays empty. Integers use -1 (or 0 for printer-state) when the
 * attribute was absent. */
typedef struct iw_ipp_attrs {
    char uri[IW_IPP_URI_MAX][128];
    int nuri;
    char model[80];            /* printer-make-and-model */
    char name[64];             /* printer-name */
    char info[96];             /* printer-info */
    char device_id[240];       /* printer-device-id (MFG, MDL, CMD) */
    char uuid[48];             /* printer-uuid */
    char dns_sd[64];           /* printer-dns-sd-name */
    char fw_name[48];          /* printer-firmware-name */
    char fw_version[40];       /* string-version, else dotted octets */
    char media_ready[96];      /* media-ready: paper loaded now */
    char media_default[48];
    char media_supported[160];
    char formats[160];         /* document-format-supported */
    char format_preferred[64];
    char pwg[80];              /* pwg-raster-document-type-supported */
    char pwg_res[80];          /* pwg-raster-document-resolution-supported */
    char ipp_versions[48];
    char ipp_features[128];
    char security[64];         /* uri-security-supported */
    char auth[64];             /* uri-authentication-supported */
    char color_modes[80];      /* print-color-mode-supported */
    char color_default[24];
    char sides[48];
    char compression[48];
    char pdf_versions[32];
    char operations[256];      /* operations-supported, decimal codes */
    char state_reasons[96];
    char charset[48];
    char language[24];         /* natural-language-configured */
    char kind[48];             /* printer-kind */
    int state;                 /* 0 unknown, else printer-state enum */
    int accepting;             /* -1 unknown, 0 no, 1 yes */
    int color;                 /* -1 unknown, 0 no, 1 yes (color-supported) */
    int ppm;                   /* -1 unknown */
    int ppm_color;             /* -1 unknown */
} iw_ipp_attrs;

/* Walk a Get-Printer-Attributes body (IPP bytes, no HTTP framing).
 * Stops at IW_IPP_CAPTURE_MAX bytes or the end-of-attributes tag.
 * False when the 8-byte IPP header is not present. */
bool iw_ipp_walk_attrs(const uint8_t *body, size_t len, iw_ipp_attrs *out);

/* Newline-separated diagnostic lines for the fields that were present.
 * No trailing newline after the last line. Returns the length written. */
size_t iw_ipp_format_discovery(const iw_ipp_attrs *attrs, char *out, size_t cap);

/* URI to save. Prefer a printer-uri-supported whose path has a "print"
 * segment (/ipp/print, not /ipp/printer). Otherwise the first supported
 * URI. When the attribute is absent, fallback (the path that returned
 * HTTP 2xx). False when nothing fits in out. */
bool iw_ipp_pick_queue(const iw_ipp_attrs *attrs, const char *fallback,
                       char *out, size_t cap);

/* When the browse saw _ipps, keep an encrypted queue. If attrs lists an
 * ipps URI, that replaces uri; otherwise an ipp:// URI gains an 's'.
 * Returns 1 when uri is ipps:// on return. */
int iw_ipp_prefer_tls(const iw_ipp_attrs *attrs, char *uri, size_t cap);

/* pwg-raster-document-type-supported, comma-joined.
 * 1 = a color type is listed (srgb / rgb), 2 = gray or black only, 0 = unknown. */
int iw_ipp_pwg_kind(const char *pwg);

/* Index of the first printer that matches the card's color mode.
 * wantColor nonzero selects kind 1; otherwise kind 2 (gray only).
 * -1 when none match. */
int iw_ipp_pick_printer(const int *kind, int n, int wantColor);

#ifdef __cplusplus
}
#endif
#endif
