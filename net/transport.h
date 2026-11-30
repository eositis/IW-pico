#ifndef IW_NET_TRANSPORT_H
#define IW_NET_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Result codes. IW_EAGAIN means "would block now, retry later" and never
 * invalidates previously accepted bytes. */
typedef enum {
    IW_OK = 0,
    IW_ECONN = -1,   /* connection refused / closed / reset */
    IW_EIO = -2,     /* transient link error */
    IW_EPROTO = -3,  /* protocol violation by peer */
    IW_EAGAIN = -4,  /* not ready; retry (never partial) */
    IW_EMEM = -5,    /* buffer space exhausted */
    IW_ETMO = -6     /* timeout */
} iw_err;

/*
 * Byte-stream transport used by the IPP client. The firmware binds this to
 * an lwIP raw PCB; the host test binds it to a POSIX socket.
 *
 * write() MUST be all-or-nothing: either every byte is accepted (copied
 * into the stack's send buffer) or IW_EAGAIN/IW_ECONN is returned and no
 * byte was taken. Callers may check buf_space() first to size requests.
 */
typedef struct iw_transport {
    void *ctx;
    iw_err (*connect)(struct iw_transport *t, const char *host, uint16_t port);
    size_t (*buf_space)(struct iw_transport *t);
    iw_err (*write)(struct iw_transport *t, const uint8_t *data, size_t len);
    /* Returns >0 bytes read, 0 for clean EOF (peer closed), negative iw_err. */
    int (*read)(struct iw_transport *t, uint8_t *buf, size_t cap);
    void (*close)(struct iw_transport *t);
    /* Set before connect(): nonzero => TLS client session (ipps). The
     * host socket transport has no TLS and ignores it. */
    uint8_t tls;
} iw_transport;

/*
 * Split "ipp://host[:port][/path]" (also "ipps://", "http://", "https://",
 * plain "host" or "host:port").  Empty/missing path becomes "/". port
 * defaults to 631 (the IANA port for both ipp and ipps). Returns IW_OK or
 * IW_EPROTO. Buffers are NUL-terminated.
 */
iw_err iw_uri_split(const char *uri, char *host, size_t hostcap,
                    uint16_t *port, char *path, size_t pathcap);

/* Nonzero when the URI scheme means TLS ("ipps://" or "https://"). */
int iw_uri_is_tls(const char *uri);

#ifdef __cplusplus
}
#endif
#endif
