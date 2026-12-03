/* Turn one mDNS answer into a printer slot.
 *
 * The firmware browse callback is only an adapter: it decodes the answer
 * owner to a dotted name and calls iw_mdns_answer. This file does not
 * include lwIP, so the host test can feed the same bytes the callback
 * sees (PTR/SRV names already uncompressed, A and TXT left raw).
 *
 * Four slots, no heap. A fifth instance is ignored. An A record is kept
 * until the SRV that names that host arrives, or applied at once when
 * the host is already known. */
#ifndef IW_NET_MDNS_BROWSE_H
#define IW_NET_MDNS_BROWSE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IW_MDNS_SLOTS 4

/* DNS RR types. Numeric so this header does not include lwIP. */
#define IW_MDNS_A    1
#define IW_MDNS_PTR  12
#define IW_MDNS_TXT  16
#define IW_MDNS_SRV  33

typedef struct iw_mdns_slot {
    char instance[64]; /* dotted service name, the answer owner */
    char ty[40];       /* TXT ty=, may be empty */
    char host[64];     /* SRV target, dotted */
    char rp[32];       /* TXT rp= without a leading slash; empty = default */
    uint8_t addr[4];
    uint16_t port;     /* host order; 0 = not seen, URI uses 631 */
    uint8_t hasAddr;
    uint8_t tls;       /* 1 when this instance was seen on an _ipps browse */
} iw_mdns_slot;

typedef struct iw_mdns_table {
    iw_mdns_slot slot[IW_MDNS_SLOTS];
    int n;
    struct {
        char host[64];
        uint8_t addr[4];
        uint8_t used;
    } a[IW_MDNS_SLOTS];
} iw_mdns_table;

void iw_mdns_table_clear(iw_mdns_table *t);

/* Decode a DNS name that contains no compression pointers.
 * Returns bytes consumed (including the root zero), or -1. */
int iw_mdns_decode_name(const uint8_t *enc, int len, char *out, size_t cap);

/* One answer. domain is the dotted owner (no trailing dot).
 * varpart is what lwIP passes to the search callback:
 *   PTR: encoded target name
 *   SRV: priority u16, weight u16, port u16, then the encoded target
 *   A:   4 address bytes
 *   TXT: length-prefixed strings (rp= and ty=)
 * tlsBrowse is 1 while the current search is _ipps._tcp.
 * Returns 1 when a slot changed. */
int iw_mdns_answer(iw_mdns_table *t, int type, const char *domain,
                   const uint8_t *varpart, int varlen, int tlsBrowse);

/* Short name for a listing: ty= when the printer sent one, otherwise
 * the first label of the instance. */
void iw_mdns_title(const iw_mdns_slot *s, char *out, size_t cap);

/* ipp:// or ipps://addr:port/rp. rp defaults to ipp/print, port to 631.
 * Returns 1 when out holds a URI. The scheme is ipps when the slot was
 * seen on an _ipps browse. */
int iw_mdns_uri(const iw_mdns_slot *s, char *out, size_t cap);

/* One printer per IPv4 address. An encrypted advertisement and a plain
 * one for the same address collapse into the encrypted slot. */
void iw_mdns_collapse(iw_mdns_table *t);

#ifdef __cplusplus
}
#endif

#endif /* IW_NET_MDNS_BROWSE_H */
