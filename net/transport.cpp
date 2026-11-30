#include "net/transport.h"

#include <cstring>

namespace {

bool validHostChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':' ||
           c == '_' || c == '[' || c == ']';
}

}  // namespace

extern "C" int iw_uri_is_tls(const char *uri) {
    return uri && (std::strncmp(uri, "ipps://", 7) == 0 ||
                   std::strncmp(uri, "https://", 8) == 0);
}

extern "C" iw_err iw_uri_split(const char *uri, char *host, size_t hostcap,
                               uint16_t *port, char *path, size_t pathcap) {
    if (!uri || !host || !port || !path || hostcap < 2 || pathcap < 2)
        return IW_EPROTO;
    const char *p = uri;
    if (std::strncmp(p, "ipp://", 6) == 0)
        p += 6;
    else if (std::strncmp(p, "ipps://", 7) == 0)
        p += 7;
    else if (std::strncmp(p, "http://", 7) == 0)
        p += 7;
    else if (std::strncmp(p, "https://", 8) == 0)
        p += 8;

    const char *slash = std::strchr(p, '/');
    const char *authEnd = slash ? slash : p + std::strlen(p);
    if (authEnd == p)
        return IW_EPROTO;

    const char *colon = nullptr;
    for (const char *q = p; q < authEnd; q++) {
        if (!validHostChar(*q))
            return IW_EPROTO;
        if (*q == ':' && !colon)
            colon = q;
    }
    const char *hostEnd = colon ? colon : authEnd;
    size_t hlen = static_cast<size_t>(hostEnd - p);
    if (hlen == 0 || hlen >= hostcap)
        return IW_EPROTO;
    std::memcpy(host, p, hlen);
    host[hlen] = '\0';

    *port = 631;
    if (colon) {
        const char *s = colon + 1;
        uint32_t v = 0;
        if (s >= authEnd || *s < '0' || *s > '9')
            return IW_EPROTO;
        for (; s < authEnd; s++) {
            if (*s < '0' || *s > '9')
                return IW_EPROTO;
            v = v * 10 + static_cast<uint32_t>(*s - '0');
            if (v > 65535)
                return IW_EPROTO;
        }
        *port = static_cast<uint16_t>(v);
    }

    if (!slash || slash[1] == '\0') {
        path[0] = '/';
        path[1] = '\0';
        return IW_OK;
    }
    size_t plen = std::strlen(slash);
    if (plen >= pathcap)
        return IW_EPROTO;
    std::memcpy(path, slash, plen + 1);
    return IW_OK;
}
