#include "net/http_ipp.h"

#include <cstdio>
#include <cstring>

namespace {

struct Writer {
    char *p;
    char *end;
    bool str(const char *s) {
        while (*s) {
            if (p >= end) return false;
            *p++ = *s++;
        }
        return true;
    }
    bool u8(uint8_t v) {
        if (p >= end) return false;
        *p++ = static_cast<char>(v);
        return true;
    }
    bool u16(uint16_t v) {
        return u8(static_cast<uint8_t>(v >> 8)) && u8(static_cast<uint8_t>(v));
    }
    bool u32(uint32_t v) {
        return u16(static_cast<uint16_t>(v >> 16)) &&
               u16(static_cast<uint16_t>(v));
    }
    // One IPP attribute (RFC 8010 4.2): value-tag, name-length + name,
    // value-length + value.  The one tag byte IS the value syntax
    // (0x41 text, 0x42 name, 0x44 keyword, 0x45 uri, 0x47 charset,
    // 0x48 naturalLanguage, 0x49 mimeMediaType).  Writing a second tag
    // byte before the value length corrupts every attribute.
    bool attr(uint8_t vtag, const char *name, const char *val) {
        size_t nlen = std::strlen(name);
        size_t vlen = std::strlen(val);
        if (!u8(vtag) || !u16(static_cast<uint16_t>(nlen))) return false;
        if (!str(name)) return false;
        return u16(static_cast<uint16_t>(vlen)) && str(val);
    }
};

}  // namespace

extern "C" size_t iw_ipp_build_request(char *buf, size_t cap, const char *path,
                                       const char *host, uint16_t port,
                                       const iw_ipp_params *p) {
    if (!buf || cap < 96 || !path || !host || !p || !p->printer_uri)
        return 0;
    Writer w{buf, buf + cap};
    if (!w.str("POST ")) return 0;
    if (!w.str(path)) return 0;
    if (!w.str(" HTTP/1.1\r\nHost: ")) return 0;
    if (!w.str(host)) return 0;
    // Always carry ":port" — even the default 631.  The EPSON matches
    // the endpoint by full authority and answers 0x0408 to a portless
    // Host on 631 (negative-control probe, printer-uri likewise needs
    // the port).
    {
        char ps[8] = {':', 0};
        int n = 1;
        char tmp[6];
        int t = 0;
        uint16_t v = port;
        do { tmp[t++] = static_cast<char>('0' + v % 10); v /= 10; } while (v);
        while (t) ps[n++] = tmp[--t];
        ps[n] = '\0';
        if (!w.str(ps)) return 0;
    }
    if (!w.str("\r\nContent-Type: application/ipp\r\n"
               "Transfer-Encoding: chunked\r\n"
               "Connection: keep-alive\r\n"
               "Cache-Control: no-cache\r\n\r\n"))
        return 0;

    // IPP 1.1 Print-Job, then end-of-attributes: the raster document
    // follows as further chunks of the same chunked body (RFC 8011 §4.1.7
    // "Print-Job with document", sent with the request).
    if (!w.u8(1) || !w.u8(1)) return 0;
    if (!w.u16(0x0002)) return 0;               // operation-id: Print-Job
    if (!w.u32(p->request_id)) return 0;
    if (!w.u8(0x01)) return 0;                  // operation-attributes tag
    // attributes-charset and attributes-natural-language (RFC 8011 4.1.4)
    // are REQUIRED, must come first, and their names must be spelled out
    // in full (an empty name means "1setOf continuation").  There is no
    // "attributes-language": a server that checks for the real name
    // answers client-error-bad-request (0x0400).
    if (!w.attr(0x47, "attributes-charset", "utf-8")) return 0;
    if (!w.attr(0x48, "attributes-natural-language", "en")) return 0;
    if (!w.attr(0x45, "printer-uri", p->printer_uri)) return 0;
    if (!w.attr(0x42, "requesting-user-name",
                p->requesting_user ? p->requesting_user : "guest"))
        return 0;
    if (!w.attr(0x42, "job-name", p->job_name ? p->job_name : "iw-pico"))
        return 0;
    if (!w.attr(0x49, "document-format", "image/pwg-raster")) return 0;
    // No compression attribute: the EPSON's parser rejects requests that
    // carry one; PWG raster is self-encoded and "none" is the default.
    if (!w.u8(0x03)) return 0;                  // end-of-attributes
    return static_cast<size_t>(w.p - buf);
}

// ---- incremental response parser ---------------------------------------

enum {
    RS_STATUS = 0,     // "HTTP/1.x SSS reason\r\n"
    RS_HDR_NAME,       // accumulating a header name, looking for ':'
    RS_CL_VALUE,       // digits of content-length
    RS_TE_VALUE,       // looking for "chunked" in transfer-encoding
    RS_CONN_VALUE,     // looking for "close" in connection
    RS_HDR_OTHER,      // irrelevant header until EOL
    RS_BODY,           // identity body
    RS_CHUNK_LEN,      // chunk-size line
    RS_CHUNK_DATA,     // chunk payload (discarded)
    RS_CHUNK_END,      // CRLF that trails every chunk payload
    RS_TRAILER,        // trailer lines after last chunk
    RS_DONE
};

static const char kHttp[] = "http/1."; // input is lowercased

static const char kCL[] = "content-length";
static const char kTE[] = "transfer-encoding";
static const char kConn[] = "connection";

extern "C" void iw_http_resp_init(iw_http_resp *r) {
    std::memset(r, 0, sizeof(*r));
    r->state = RS_STATUS;
}

extern "C" iw_err iw_http_resp_byte(iw_http_resp *r, uint8_t b0) {
    if (r->state == RS_DONE || b0 == '\n') {
        // '\n' handling is per-state below except when done.
        if (r->state == RS_DONE) return IW_OK;
    }
    char b = static_cast<char>((b0 >= 'A' && b0 <= 'Z') ? b0 + 32 : b0);

    // Payload byte of an identity body or a chunk. Capture the IPP
    // operation-status-code (body bytes 2..3): CUPS and the EPSON both
    // reply HTTP 200 for jobs the IPP layer rejected, so the HTTP status
    // alone can hide a 0x04xx failure. An optional grab buffer keeps the
    // same bytes for `ipp find`; the job stream leaves it NULL.
    if ((r->state == RS_BODY || r->state == RS_CHUNK_DATA) && r->left > 0) {
        if (r->capture && r->captureLen < r->captureMax)
            r->capture[r->captureLen++] = b0;
        if (r->bodySeen < 4) {
            if (r->bodySeen == 2) r->ippStatus = static_cast<uint16_t>(b0 << 8);
            if (r->bodySeen == 3) r->ippStatus |= b0;
            r->bodySeen++;
        }
    }

    switch (r->state) {
        case RS_STATUS: {
            if (b == '\r') return IW_OK;
            if (b == '\n') {
                if (r->aux < 7 || r->value < 100) return IW_EPROTO;
                r->status = static_cast<uint16_t>(r->value);
                r->aux = 0;
                r->lineLen = 0;
                r->value = 0;
                r->state = RS_HDR_NAME;
                return IW_OK;
            }
            if (r->aux < 7) {  // still matching "HTTP/1."
                if (b != kHttp[r->aux]) return IW_EPROTO;
                r->aux++;
                return IW_OK;
            }
            if (r->aux == 7) {  // minor version digit
                if (b < '0' || b > '9') return IW_EPROTO;
                r->aux = 8;
                return IW_OK;
            }
            if (r->aux == 8) {  // space
                if (b != ' ') return IW_EPROTO;
                r->aux = 9;
                return IW_OK;
            }
            if (r->aux >= 12) return IW_OK;  // reason phrase: swallow
            // status digits (exactly three)
            if (b < '0' || b > '9') return IW_EPROTO;
            r->value = r->value * 10 + (b - '0');
            r->aux++;
            return IW_OK;
        }
        case RS_HDR_NAME: {
            if (b == '\n') {
                // Empty line: end of headers.
                if (r->chunked) {
                    r->state = RS_CHUNK_LEN;
                    r->value = 0;
                    return IW_OK;
                }
                r->state = RS_BODY;  // contentLeft already in r->left
                if (r->left == 0) {
                    r->complete = 1;
                    r->ok = (r->status >= 200 && r->status <= 299);
                    r->state = RS_DONE;
                }
                return IW_OK;
            }
            if (b == ':') {
                if (r->lineLen == 0) return IW_EPROTO;
                r->line[r->lineLen < 23 ? r->lineLen : 23] = '\0';
                if (std::strcmp(r->line, kCL) == 0) {
                    r->state = RS_CL_VALUE;
                    r->value = 0;
                } else if (std::strcmp(r->line, kTE) == 0) {
                    r->state = RS_TE_VALUE;
                    r->aux = 0;
                } else if (std::strcmp(r->line, kConn) == 0) {
                    r->state = RS_CONN_VALUE;
                    r->aux = 0;
                } else {
                    r->state = RS_HDR_OTHER;
                }
                return IW_OK;
            }
            if (b == '\r') {  // bare CR: expect LF next (handled by \n case)
                return IW_OK;
            }
            if (r->lineLen < 23 && b >= 'a' && b <= 'z')
                r->line[r->lineLen++] = b;
            else if (b >= '0' && b <= '9' && r->lineLen < 23)
                r->line[r->lineLen++] = b;
            else if (r->lineLen < 23 && (b == '-' || b == '_'))
                r->line[r->lineLen++] = b;
            else {
                // weird name char: ignore the rest of the line's identity
                r->lineLen = 24;  // force mismatch
            }
            return IW_OK;
        }
        case RS_CL_VALUE: {
            if (b == '\n') {
                r->left = static_cast<uint32_t>(r->value);
                r->state = RS_HDR_NAME;
                r->lineLen = 0;
                return IW_OK;
            }
            if (b >= '0' && b <= '9') {
                if (static_cast<uint32_t>(r->value) > 0xFFFFF0u) return IW_EPROTO;
                r->value = r->value * 10 + (b - '0');
            }
            return IW_OK;  // spaces tolerated
        }
        case RS_TE_VALUE:
        case RS_CONN_VALUE: {
            if (b == '\n') {
                r->state = RS_HDR_NAME;
                r->lineLen = 0;
                return IW_OK;
            }
            // match the token ("chunked" / "close") anywhere in the value
            static const char kTok[2][8] = {"chunked", "close"};
            static const unsigned kLen[2] = {7, 5};
            const int which = (r->state == RS_CONN_VALUE) ? 1 : 0;
            const char *tok = kTok[which];
            const unsigned tl = kLen[which];
            const char want = (r->aux < tl) ? tok[r->aux] : '\1';
            if (b == want) {
                r->aux++;
                if (r->aux == tl) {
                    if (which)
                        r->close = 1;
                    else
                        r->chunked = 1;
                    r->aux = 0;  // keep scanning: "close, chunked"
                }
            } else {
                r->aux = (b == tok[0]) ? 1 : 0;
            }
            return IW_OK;
        }
        case RS_HDR_OTHER: {
            if (b == '\n') {
                r->state = RS_HDR_NAME;
                r->lineLen = 0;
            }
            return IW_OK;
        }
        case RS_BODY: {
            if (r->left > 0) r->left--;
            if (r->left == 0) {
                r->complete = 1;
                r->ok = (r->status >= 200 && r->status <= 299);
                r->state = RS_DONE;
            }
            return IW_OK;
        }
        case RS_CHUNK_LEN: {
            if (b == '\n') {
                if (r->value == 0) {
                    r->state = RS_TRAILER;
                    r->lineLen = 0;
                    return IW_OK;
                }
                r->left = static_cast<uint32_t>(r->value);
                r->state = RS_CHUNK_DATA;
                r->value = 0;
                return IW_OK;
            }
            if (b >= '0' && b <= '9')
                r->value = r->value * 16 + (b - '0');
            else if (b >= 'a' && b <= 'f')
                r->value = r->value * 16 + (b - 'a' + 10);
            else if (b == '\r' || b == ' ' || b == '\t')
                return IW_OK;
            else
                return IW_EPROTO;  // chunk extensions ignored would be ';'
            return IW_OK;
        }
        case RS_CHUNK_DATA: {
            if (r->left > 0) {
                if (--r->left == 0) {
                    // Payload done; the CRLF and the next size line (or
                    // the final 0-chunk) follow.
                    r->state = RS_CHUNK_END;
                }
                return IW_OK;
            }
            return IW_EPROTO;  // unreachable: we leave at left == 0
        }
        case RS_CHUNK_END: {
            if (b == '\r') return IW_OK;
            if (b == '\n') {
                r->state = RS_CHUNK_LEN;
                r->value = 0;
                return IW_OK;
            }
            return IW_EPROTO;  // malformed: payload must end with CRLF
        }
        case RS_TRAILER: {
            if (b == '\r') return IW_OK;  // CR is not line content
            if (b == '\n') {
                if (r->lineLen == 0) {
                    r->complete = 1;
                    r->ok = (r->status >= 200 && r->status <= 299);
                    r->state = RS_DONE;
                }
                r->lineLen = 0;
                return IW_OK;
            }
            r->lineLen = 1;  // some trailer line
            return IW_OK;
        }
        default:
            return IW_OK;
    }
}

namespace {

bool nameIs(const char *name, int nlen, const char *lit) {
    size_t L = std::strlen(lit);
    return nlen == static_cast<int>(L) && std::memcmp(name, lit, L) == 0;
}

void appendText(char *dst, size_t cap, const uint8_t *v, size_t n) {
    if (!dst || cap == 0)
        return;
    size_t len = std::strlen(dst);
    if (len > 0) {
        if (len + 2 >= cap)
            return;
        dst[len++] = ',';
        dst[len++] = ' ';
        dst[len] = '\0';
    }
    for (size_t i = 0; i < n && len + 1 < cap; i++) {
        unsigned char c = v[i];
        if (c < 32 || c > 126)
            c = '?';
        dst[len++] = static_cast<char>(c);
    }
    dst[len] = '\0';
}

void appendStr(char *dst, size_t cap, const char *s) {
    appendText(dst, cap, reinterpret_cast<const uint8_t *>(s), std::strlen(s));
}

int32_t ippI32(const uint8_t *v, size_t n) {
    if (n != 4)
        return 0;
    return (int32_t)((uint32_t)v[0] << 24 | (uint32_t)v[1] << 16 |
                     (uint32_t)v[2] << 8 | v[3]);
}

/* printer-firmware-version is an octetString. Up to four bytes become
 * "1.2.3.4"; a longer value is hex. */
void appendOctets(char *dst, size_t cap, const uint8_t *v, size_t n) {
    char tmp[48];
    size_t pos = 0;
    if (n >= 1 && n <= 4) {
        for (size_t i = 0; i < n && pos + 4 < sizeof tmp; i++) {
            if (i)
                tmp[pos++] = '.';
            pos += (size_t)std::snprintf(tmp + pos, sizeof tmp - pos, "%u", v[i]);
        }
    } else {
        for (size_t i = 0; i < n && pos + 3 < sizeof tmp; i++)
            pos += (size_t)std::snprintf(tmp + pos, sizeof tmp - pos, "%02x", v[i]);
    }
    tmp[pos] = '\0';
    appendStr(dst, cap, tmp);
}

void appendResolution(char *dst, size_t cap, const uint8_t *v, size_t n) {
    if (n < 9)
        return;
    int32_t x = ippI32(v, 4);
    int32_t y = ippI32(v + 4, 4);
    const char *unit = v[8] == 3 ? "dpi" : v[8] == 4 ? "dpcm" : "";
    char tmp[32];
    std::snprintf(tmp, sizeof tmp, "%ld x %ld%s%s", (long)x, (long)y,
                  unit[0] ? " " : "", unit);
    appendStr(dst, cap, tmp);
}

void noteText(iw_ipp_attrs *out, const char *name, int nameLen,
              const uint8_t *v, size_t n) {
    if (nameIs(name, nameLen, "printer-uri-supported")) {
        if (out->nuri < IW_IPP_URI_MAX && n < 128) {
            std::memcpy(out->uri[out->nuri], v, n);
            out->uri[out->nuri][n] = '\0';
            out->nuri++;
        }
    } else if (nameIs(name, nameLen, "printer-make-and-model")) {
        if (out->model[0] == '\0')
            appendText(out->model, sizeof out->model, v, n);
    } else if (nameIs(name, nameLen, "printer-name"))
        appendText(out->name, sizeof out->name, v, n);
    else if (nameIs(name, nameLen, "printer-info"))
        appendText(out->info, sizeof out->info, v, n);
    else if (nameIs(name, nameLen, "printer-device-id"))
        appendText(out->device_id, sizeof out->device_id, v, n);
    else if (nameIs(name, nameLen, "printer-uuid"))
        appendText(out->uuid, sizeof out->uuid, v, n);
    else if (nameIs(name, nameLen, "printer-dns-sd-name"))
        appendText(out->dns_sd, sizeof out->dns_sd, v, n);
    else if (nameIs(name, nameLen, "printer-firmware-name"))
        appendText(out->fw_name, sizeof out->fw_name, v, n);
    else if (nameIs(name, nameLen, "printer-firmware-string-version")) {
        out->fw_version[0] = '\0';
        appendText(out->fw_version, sizeof out->fw_version, v, n);
    } else if (nameIs(name, nameLen, "media-ready"))
        appendText(out->media_ready, sizeof out->media_ready, v, n);
    else if (nameIs(name, nameLen, "media-default"))
        appendText(out->media_default, sizeof out->media_default, v, n);
    else if (nameIs(name, nameLen, "media-supported"))
        appendText(out->media_supported, sizeof out->media_supported, v, n);
    else if (nameIs(name, nameLen, "document-format-supported"))
        appendText(out->formats, sizeof out->formats, v, n);
    else if (nameIs(name, nameLen, "document-format-preferred"))
        appendText(out->format_preferred, sizeof out->format_preferred, v, n);
    else if (nameIs(name, nameLen, "pwg-raster-document-type-supported"))
        appendText(out->pwg, sizeof out->pwg, v, n);
    else if (nameIs(name, nameLen, "ipp-versions-supported"))
        appendText(out->ipp_versions, sizeof out->ipp_versions, v, n);
    else if (nameIs(name, nameLen, "ipp-features-supported"))
        appendText(out->ipp_features, sizeof out->ipp_features, v, n);
    else if (nameIs(name, nameLen, "uri-security-supported"))
        appendText(out->security, sizeof out->security, v, n);
    else if (nameIs(name, nameLen, "uri-authentication-supported"))
        appendText(out->auth, sizeof out->auth, v, n);
    else if (nameIs(name, nameLen, "print-color-mode-supported"))
        appendText(out->color_modes, sizeof out->color_modes, v, n);
    else if (nameIs(name, nameLen, "print-color-mode-default"))
        appendText(out->color_default, sizeof out->color_default, v, n);
    else if (nameIs(name, nameLen, "sides-supported"))
        appendText(out->sides, sizeof out->sides, v, n);
    else if (nameIs(name, nameLen, "compression-supported"))
        appendText(out->compression, sizeof out->compression, v, n);
    else if (nameIs(name, nameLen, "pdf-versions-supported"))
        appendText(out->pdf_versions, sizeof out->pdf_versions, v, n);
    else if (nameIs(name, nameLen, "printer-state-reasons"))
        appendText(out->state_reasons, sizeof out->state_reasons, v, n);
    else if (nameIs(name, nameLen, "charset-supported"))
        appendText(out->charset, sizeof out->charset, v, n);
    else if (nameIs(name, nameLen, "natural-language-configured"))
        appendText(out->language, sizeof out->language, v, n);
    else if (nameIs(name, nameLen, "printer-kind"))
        appendText(out->kind, sizeof out->kind, v, n);
}

// A queue path, not the printer-object path: "/ipp/print" matches,
// "/ipp/printer" does not.
bool pathHasPrint(const char *uri) {
    const char *scheme = std::strstr(uri, "://");
    const char *path = scheme ? std::strchr(scheme + 3, '/') : std::strchr(uri, '/');
    if (!path)
        return false;
    for (const char *s = path; (s = std::strstr(s, "/print")) != nullptr; s++) {
        char c = s[6];
        if (c == '\0' || c == '/' || c == '?')
            return true;
    }
    return false;
}

}  // namespace

extern "C" bool iw_ipp_walk_attrs(const uint8_t *body, size_t len,
                                  iw_ipp_attrs *out) {
    if (!out)
        return false;
    std::memset(out, 0, sizeof *out);
    out->accepting = -1;
    out->color = -1;
    out->ppm = -1;
    out->ppm_color = -1;
    if (!body)
        return false;
    size_t lim = len < IW_IPP_CAPTURE_MAX ? len : IW_IPP_CAPTURE_MAX;
    if (lim < 8)
        return false;

    char name[64];
    int nameLen = 0;
    size_t i = 8;  // version, status, request-id
    while (i < lim) {
        uint8_t tag = body[i++];
        if (tag < 0x10) {
            if (tag == 0x03)
                break;  // end-of-attributes
            nameLen = 0;
            continue;
        }
        if (i + 2 > lim)
            break;
        unsigned nlen = (static_cast<unsigned>(body[i]) << 8) | body[i + 1];
        i += 2;
        if (i + nlen > lim)
            break;
        if (nlen > 0) {
            int keep = nlen < 63 ? static_cast<int>(nlen) : 63;
            std::memcpy(name, body + i, static_cast<size_t>(keep));
            name[keep] = '\0';
            nameLen = keep;
        }
        i += nlen;
        if (i + 2 > lim)
            break;
        unsigned vlen = (static_cast<unsigned>(body[i]) << 8) | body[i + 1];
        i += 2;
        if (i + vlen > lim)
            break;
        const uint8_t *val = body + i;
        i += vlen;
        if (nameLen == 0 || vlen == 0)
            continue;
        if (tag >= 0x40 && tag <= 0x5F) {
            noteText(out, name, nameLen, val, vlen);
            continue;
        }
        if (tag == 0x21 && nameIs(name, nameLen, "pages-per-minute"))
            out->ppm = (int)ippI32(val, vlen);
        else if (tag == 0x21 && nameIs(name, nameLen, "pages-per-minute-color"))
            out->ppm_color = (int)ippI32(val, vlen);
        else if (tag == 0x22 && nameIs(name, nameLen, "printer-is-accepting-jobs") &&
                 vlen == 1)
            out->accepting = val[0] ? 1 : 0;
        else if (tag == 0x22 && nameIs(name, nameLen, "color-supported") && vlen == 1)
            out->color = val[0] ? 1 : 0;
        else if (tag == 0x23 && nameIs(name, nameLen, "printer-state"))
            out->state = (int)ippI32(val, vlen);
        else if (tag == 0x23 && nameIs(name, nameLen, "operations-supported")) {
            char num[16];
            std::snprintf(num, sizeof num, "%ld", (long)ippI32(val, vlen));
            appendStr(out->operations, sizeof out->operations, num);
        } else if (tag == 0x30 && nameIs(name, nameLen, "printer-firmware-version") &&
                   out->fw_version[0] == '\0')
            appendOctets(out->fw_version, sizeof out->fw_version, val, vlen);
        else if (tag == 0x32 &&
                 nameIs(name, nameLen, "pwg-raster-document-resolution-supported"))
            appendResolution(out->pwg_res, sizeof out->pwg_res, val, vlen);
    }
    return true;
}

static size_t addLine(char *out, size_t cap, size_t pos, const char *key,
                      const char *val) {
    if (!val || !val[0] || pos >= cap)
        return pos;
    int n = std::snprintf(out + pos, cap - pos, "%s%s %s", pos ? "\n" : "", key, val);
    if (n < 0)
        return pos;
    if ((size_t)n >= cap - pos)
        return cap - 1;
    return pos + (size_t)n;
}

extern "C" size_t iw_ipp_format_discovery(const iw_ipp_attrs *a, char *out,
                                          size_t cap) {
    if (!out || cap == 0)
        return 0;
    out[0] = '\0';
    if (!a)
        return 0;
    size_t n = 0;
    n = addLine(out, cap, n, "make-model", a->model);
    n = addLine(out, cap, n, "printer-name", a->name);
    n = addLine(out, cap, n, "printer-info", a->info);
    n = addLine(out, cap, n, "device-id", a->device_id);
    n = addLine(out, cap, n, "uuid", a->uuid);
    n = addLine(out, cap, n, "dns-sd", a->dns_sd);
    n = addLine(out, cap, n, "firmware", a->fw_name);
    n = addLine(out, cap, n, "firmware-ver", a->fw_version);
    if (a->state) {
        const char *st = a->state == 3 ? "idle" :
                         a->state == 4 ? "processing" :
                         a->state == 5 ? "stopped" : "";
        char tmp[24];
        if (st[0])
            std::snprintf(tmp, sizeof tmp, "%s (%d)", st, a->state);
        else
            std::snprintf(tmp, sizeof tmp, "%d", a->state);
        n = addLine(out, cap, n, "state", tmp);
    }
    if (a->accepting >= 0)
        n = addLine(out, cap, n, "accepting", a->accepting ? "yes" : "no");
    n = addLine(out, cap, n, "state-reasons", a->state_reasons);
    n = addLine(out, cap, n, "media-ready", a->media_ready);
    n = addLine(out, cap, n, "media-default", a->media_default);
    n = addLine(out, cap, n, "media-supported", a->media_supported);
    n = addLine(out, cap, n, "ipp-versions", a->ipp_versions);
    n = addLine(out, cap, n, "ipp-features", a->ipp_features);
    n = addLine(out, cap, n, "security", a->security);
    n = addLine(out, cap, n, "auth", a->auth);
    n = addLine(out, cap, n, "formats", a->formats);
    n = addLine(out, cap, n, "format-preferred", a->format_preferred);
    n = addLine(out, cap, n, "pwg-types", a->pwg);
    n = addLine(out, cap, n, "pwg-res", a->pwg_res);
    n = addLine(out, cap, n, "color-modes", a->color_modes);
    n = addLine(out, cap, n, "color-default", a->color_default);
    if (a->color >= 0)
        n = addLine(out, cap, n, "color-supported", a->color ? "yes" : "no");
    n = addLine(out, cap, n, "sides", a->sides);
    n = addLine(out, cap, n, "compression", a->compression);
    n = addLine(out, cap, n, "pdf-versions", a->pdf_versions);
    n = addLine(out, cap, n, "operations", a->operations);
    n = addLine(out, cap, n, "charset", a->charset);
    n = addLine(out, cap, n, "language", a->language);
    n = addLine(out, cap, n, "printer-kind", a->kind);
    if (a->ppm >= 0) {
        char tmp[16];
        std::snprintf(tmp, sizeof tmp, "%d", a->ppm);
        n = addLine(out, cap, n, "ppm", tmp);
    }
    if (a->ppm_color >= 0) {
        char tmp[16];
        std::snprintf(tmp, sizeof tmp, "%d", a->ppm_color);
        n = addLine(out, cap, n, "ppm-color", tmp);
    }
    for (int u = 0; u < a->nuri && u < IW_IPP_URI_MAX; u++)
        n = addLine(out, cap, n, "uri", a->uri[u]);
    return n;
}

extern "C" bool iw_ipp_pick_queue(const iw_ipp_attrs *attrs,
                                  const char *fallback, char *out, size_t cap) {
    if (!out || cap == 0)
        return false;
    out[0] = '\0';
    const char *chosen = nullptr;
    if (attrs) {
        for (int i = 0; i < attrs->nuri; i++) {
            if (pathHasPrint(attrs->uri[i])) {
                chosen = attrs->uri[i];
                break;
            }
        }
        if (!chosen && attrs->nuri > 0)
            chosen = attrs->uri[0];
    }
    if (!chosen || !chosen[0])
        chosen = fallback;
    if (!chosen || !chosen[0])
        return false;
    size_t n = std::strlen(chosen);
    if (n >= cap)
        return false;
    std::memcpy(out, chosen, n + 1);
    return true;
}

static const char *uri_path(const char *uri) {
    const char *p = std::strstr(uri, "://");
    if (!p)
        return uri;
    p += 3;
    while (*p && *p != '/')
        p++;
    return *p ? p : "/";
}

static bool copy_fit(char *dst, size_t cap, const char *src) {
    size_t n = std::strlen(src);
    if (n >= cap)
        return false;
    std::memcpy(dst, src, n + 1);
    return true;
}

extern "C" int iw_ipp_prefer_tls(const iw_ipp_attrs *attrs, char *uri, size_t cap) {
    const char *path;
    const char *any = nullptr;
    if (!uri || cap == 0 || !uri[0])
        return 0;
    if (std::strncmp(uri, "ipps://", 7) == 0)
        return 1;
    path = uri_path(uri);
    if (attrs) {
        for (int i = 0; i < attrs->nuri; i++) {
            if (std::strncmp(attrs->uri[i], "ipps://", 7) != 0)
                continue;
            if (!any)
                any = attrs->uri[i];
            if (std::strcmp(uri_path(attrs->uri[i]), path) == 0)
                return copy_fit(uri, cap, attrs->uri[i]) ? 1 : 0;
        }
        if (any && copy_fit(uri, cap, any))
            return 1;
    }
    /* The browse saw _ipps even when the attribute list did not say so. */
    if (std::strncmp(uri, "ipp://", 6) == 0) {
        size_t n = std::strlen(uri);
        if (n + 1 >= cap)
            return 0;
        std::memmove(uri + 4, uri + 3, n - 3 + 1);
        uri[3] = 's';
        return 1;
    }
    return 0;
}

extern "C" int iw_ipp_pwg_kind(const char *pwg) {
    char buf[96];
    size_t i;
    int color = 0;
    int gray = 0;
    if (!pwg || !pwg[0])
        return 0;
    for (i = 0; pwg[i] && i + 1 < sizeof buf; i++) {
        char c = pwg[i];
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c + 32);
        buf[i] = c;
    }
    buf[i] = '\0';
    if (std::strstr(buf, "rgb"))
        color = 1;
    if (std::strstr(buf, "gray") || std::strstr(buf, "grey") ||
        std::strstr(buf, "black"))
        gray = 1;
    if (color)
        return 1;
    if (gray)
        return 2;
    return 0;
}

extern "C" int iw_ipp_pick_printer(const int *kind, int n, int wantColor) {
    int want = wantColor ? 1 : 2;
    if (!kind || n <= 0)
        return -1;
    for (int i = 0; i < n; i++) {
        if (kind[i] == want)
            return i;
    }
    return -1;
}
