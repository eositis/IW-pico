#include "net/mdns_browse.h"

#include <stdio.h>
#include <string.h>

static int icmp(const char *a, const char *b) {
    for (;;) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
        if (ca != cb || ca == 0)
            return (int)ca - (int)cb;
    }
}

static void copy_text(char *dst, size_t cap, const uint8_t *src, int n) {
    size_t i;
    if (cap == 0)
        return;
    if (n < 0)
        n = 0;
    if ((size_t)n >= cap)
        n = (int)cap - 1;
    for (i = 0; i < (size_t)n; i++) {
        unsigned char c = src[i];
        dst[i] = (c >= 0x20 && c <= 0x7e) ? (char)c : '?';
    }
    dst[i] = '\0';
}

static int find_slot(const iw_mdns_table *t, const char *instance) {
    int i;
    for (i = 0; i < t->n; i++) {
        if (icmp(t->slot[i].instance, instance) == 0)
            return i;
    }
    return -1;
}

static void fit(char *dst, size_t cap, const char *src) {
    copy_text(dst, cap, (const uint8_t *)src, (int)strlen(src));
}

static int add_slot(iw_mdns_table *t, const char *instance) {
    char key[64];
    int i;
    memset(key, 0, sizeof key);
    fit(key, sizeof key, instance);
    if (!key[0])
        return -1;
    i = find_slot(t, key);
    if (i >= 0)
        return i;
    if (t->n >= IW_MDNS_SLOTS)
        return -1;
    i = t->n++;
    memset(&t->slot[i], 0, sizeof t->slot[i]);
    memcpy(t->slot[i].instance, key, sizeof key);
    return i;
}

static void remember_a(iw_mdns_table *t, const char *host, const uint8_t addr[4]) {
    int i;
    int freeSlot = -1;
    for (i = 0; i < IW_MDNS_SLOTS; i++) {
        if (!t->a[i].used) {
            if (freeSlot < 0)
                freeSlot = i;
            continue;
        }
        if (icmp(t->a[i].host, host) == 0) {
            memcpy(t->a[i].addr, addr, 4);
            return;
        }
    }
    if (freeSlot < 0)
        return;
    copy_text(t->a[freeSlot].host, sizeof t->a[freeSlot].host,
              (const uint8_t *)host, (int)strlen(host));
    memcpy(t->a[freeSlot].addr, addr, 4);
    t->a[freeSlot].used = 1;
}

static void apply_cached_a(iw_mdns_table *t, iw_mdns_slot *s) {
    int i;
    if (!s->host[0])
        return;
    for (i = 0; i < IW_MDNS_SLOTS; i++) {
        if (t->a[i].used && icmp(t->a[i].host, s->host) == 0) {
            memcpy(s->addr, t->a[i].addr, 4);
            s->hasAddr = 1;
            return;
        }
    }
}

void iw_mdns_table_clear(iw_mdns_table *t) {
    if (t)
        memset(t, 0, sizeof *t);
}

int iw_mdns_decode_name(const uint8_t *enc, int len, char *out, size_t cap) {
    int i = 0;
    size_t o = 0;
    int first = 1;
    if (!enc || !out || cap == 0 || len <= 0)
        return -1;
    while (i < len) {
        int lab = enc[i++];
        if (lab == 0) {
            if (o == 0)
                return -1;
            out[o] = '\0';
            return i;
        }
        if ((lab & 0xC0) == 0xC0)
            return -1;
        if (lab > 63 || i + lab > len)
            return -1;
        if (!first) {
            if (o + 1 >= cap)
                return -1;
            out[o++] = '.';
        }
        first = 0;
        if (o + (size_t)lab >= cap)
            return -1;
        memcpy(out + o, enc + i, (size_t)lab);
        o += (size_t)lab;
        i += lab;
    }
    return -1;
}

static void take_txt(iw_mdns_slot *s, const uint8_t *v, int n) {
    int i = 0;
    while (i < n) {
        int len = v[i++];
        const uint8_t *p;
        if (len <= 0 || i + len > n)
            break;
        p = v + i;
        if (len > 3 && (p[0] == 'r' || p[0] == 'R') &&
            (p[1] == 'p' || p[1] == 'P') && p[2] == '=') {
            const uint8_t *val = p + 3;
            int vn = len - 3;
            if (vn > 0 && val[0] == '/') {
                val++;
                vn--;
            }
            if (vn > 0)
                copy_text(s->rp, sizeof s->rp, val, vn);
        } else if (len > 3 && (p[0] == 't' || p[0] == 'T') &&
                   (p[1] == 'y' || p[1] == 'Y') && p[2] == '=') {
            copy_text(s->ty, sizeof s->ty, p + 3, len - 3);
        }
        i += len;
    }
}

int iw_mdns_answer(iw_mdns_table *t, int type, const char *domain,
                   const uint8_t *varpart, int varlen, int tlsBrowse) {
    char decoded[96];
    int slot;
    if (!t || !domain || !domain[0])
        return 0;
    if (varlen < 0)
        varlen = 0;
    if (varlen > 0 && !varpart)
        return 0;

    if (type == IW_MDNS_A) {
        char host[64];
        int i;
        if (varlen != 4)
            return 0;
        fit(host, sizeof host, domain);
        remember_a(t, host, varpart);
        for (i = 0; i < t->n; i++) {
            if (t->slot[i].host[0] && icmp(t->slot[i].host, host) == 0) {
                memcpy(t->slot[i].addr, varpart, 4);
                t->slot[i].hasAddr = 1;
            }
        }
        return 1;
    }

    if (type == IW_MDNS_PTR) {
        if (iw_mdns_decode_name(varpart, varlen, decoded, sizeof decoded) < 0)
            return 0;
        slot = add_slot(t, decoded);
    } else if (type == IW_MDNS_SRV || type == IW_MDNS_TXT) {
        slot = add_slot(t, domain);
    } else {
        return 0;
    }
    if (slot < 0)
        return 0;
    if (tlsBrowse)
        t->slot[slot].tls = 1;

    if (type == IW_MDNS_SRV) {
        uint16_t port;
        if (varlen < 6)
            return 0;
        port = (uint16_t)((varpart[4] << 8) | varpart[5]);
        t->slot[slot].port = port;
        if (iw_mdns_decode_name(varpart + 6, varlen - 6, decoded,
                                sizeof decoded) > 0) {
            copy_text(t->slot[slot].host, sizeof t->slot[slot].host,
                      (const uint8_t *)decoded, (int)strlen(decoded));
            apply_cached_a(t, &t->slot[slot]);
        }
    } else if (type == IW_MDNS_TXT) {
        take_txt(&t->slot[slot], varpart, varlen);
    }
    return 1;
}

void iw_mdns_title(const iw_mdns_slot *s, char *out, size_t cap) {
    const char *src;
    size_t n, i;
    if (!out || cap == 0)
        return;
    out[0] = '\0';
    if (!s)
        return;
    src = s->ty[0] ? s->ty : s->instance;
    n = 0;
    while (src[n] && (s->ty[0] || src[n] != '.') && n + 1 < cap)
        n++;
    for (i = 0; i < n; i++)
        out[i] = src[i];
    out[n] = '\0';
}

static void fill_blank(char *dst, size_t cap, const char *src) {
    if (dst[0] || !src || !src[0])
        return;
    copy_text(dst, cap, (const uint8_t *)src, (int)strlen(src));
}

void iw_mdns_collapse(iw_mdns_table *t) {
    int i = 0;
    if (!t)
        return;
    while (i < t->n) {
        int j;
        if (!t->slot[i].hasAddr) {
            i++;
            continue;
        }
        j = i + 1;
        while (j < t->n) {
            iw_mdns_slot merged;
            const iw_mdns_slot *pref;
            const iw_mdns_slot *other;
            if (!t->slot[j].hasAddr ||
                memcmp(t->slot[i].addr, t->slot[j].addr, 4) != 0) {
                j++;
                continue;
            }
            /* The encrypted advertisement is the one we keep. */
            if (t->slot[j].tls && !t->slot[i].tls) {
                pref = &t->slot[j];
                other = &t->slot[i];
            } else {
                pref = &t->slot[i];
                other = &t->slot[j];
            }
            merged = *pref;
            merged.tls = (uint8_t)(t->slot[i].tls || t->slot[j].tls);
            fill_blank(merged.ty, sizeof merged.ty, other->ty);
            fill_blank(merged.rp, sizeof merged.rp, other->rp);
            fill_blank(merged.host, sizeof merged.host, other->host);
            fill_blank(merged.instance, sizeof merged.instance, other->instance);
            if (!merged.port)
                merged.port = other->port;
            if (!merged.hasAddr && other->hasAddr) {
                memcpy(merged.addr, other->addr, 4);
                merged.hasAddr = 1;
            }
            t->slot[i] = merged;
            t->slot[j] = t->slot[t->n - 1];
            memset(&t->slot[t->n - 1], 0, sizeof t->slot[0]);
            t->n--;
        }
        i++;
    }
}

int iw_mdns_uri(const iw_mdns_slot *s, char *out, size_t cap) {
    const char *rp;
    unsigned port;
    int n;
    if (!s || !s->hasAddr || !out || cap == 0)
        return 0;
    rp = s->rp[0] ? s->rp : "ipp/print";
    if (rp[0] == '/')
        rp++;
    port = s->port ? s->port : 631;
    n = snprintf(out, cap, "%s://%u.%u.%u.%u:%u/%s",
                 s->tls ? "ipps" : "ipp",
                 s->addr[0], s->addr[1], s->addr[2], s->addr[3],
                 port, rp);
    return n > 0 && (size_t)n < cap;
}
