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
} iw_http_resp;

void iw_http_resp_init(iw_http_resp *r);

/* Feed one response byte. IW_EPROTO on malformed framing. When
 * r->complete == 1, the response ended; r->ok says whether the status
 * code was 2xx. */
iw_err iw_http_resp_byte(iw_http_resp *r, uint8_t b);

#ifdef __cplusplus
}
#endif
#endif
