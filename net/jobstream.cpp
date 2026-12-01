#include "net/jobstream.h"

#include <cstdio>
#include <cstring>

namespace {

// Hex chunk-size line writer (values stay < 65536).
size_t putHexChunk(uint8_t *out, size_t n) {
    static const char *kHex = "0123456789abcdef";
    char h[4] = {kHex[(n >> 12) & 15], kHex[(n >> 8) & 15], kHex[(n >> 4) & 15],
                 kHex[n & 15]};
    size_t i = 0;
    while (i < 3 && h[i] == '0') i++;  // strip leading zeros, keep one
    size_t w = 0;
    for (; i < 4; i++) out[w++] = static_cast<uint8_t>(h[i]);
    out[w++] = '\r';
    out[w++] = '\n';
    return w;
}

// Expand one packed 1bpp row (MSB-first, bit set = ink) to sgray_8:
// ink 0x00, paper 0xFF.  The wire format is sgray_8 because the EPSON
// gate rejects black_1 (supported list is sgray_8/srgb_8 only).
void expandGrayRow(const uint8_t *packed, int bpl, int widthPx,
                   uint8_t *out) {
    int x = 0;
    for (int i = 0; i < bpl && x < widthPx; i++)
        for (int k = 7; k >= 0 && x < widthPx; k--, x++)
            out[x] = (packed[i] >> k) & 1u ? 0x00 : 0xFF;
}

}  // namespace

bool JobStream::RingSink::write(const uint8_t *data, size_t len) {
    return js_->appendChunk(data, len);
}

bool JobStream::begin(iw_transport *t, const char *ippUri, uint8_t *ring,
                      size_t ringCap, uint8_t *scratch, size_t scratchCap) {
    if (!t || !ippUri || !ring || !scratch || ringCap < 2048 ||
        scratchCap < 2048)
        return false;
    t_ = t;
    ring_ = ring;
    cap_ = ringCap;
    off_ = len_ = 0;
    scratch_ = scratch;
    scratchCap_ = scratchCap;
    if (iw_uri_split(ippUri, host_, sizeof(host_), &port_, path_,
                     sizeof(path_)) != IW_OK)
        return false;
    size_t ul = std::strlen(ippUri);
    if (ul >= sizeof(uri_))
        return false;
    std::memcpy(uri_, ippUri, ul + 1);
    connected_ = false;
    tls_ = iw_uri_is_tls(ippUri) != 0;
    return true;
}

void JobStream::setTls(bool on) {
    if (on == tls_)
        return;
    disconnect();
    tls_ = on;
    // Same printer, other scheme: the URI a printer sees must match the
    // transport it arrived on.  uri_ is 192 bytes; host+port+path are
    // bounded well below that (64+5+96).
    std::snprintf(uri_, sizeof(uri_), "%s://%s:%u%s", on ? "ipps" : "ipp",
                  host_, static_cast<unsigned>(port_), path_);
}

// Replace only the printer-uri attribute sent on the wire; the dial
// target (host/port/path) stays as parsed from the config URI.  Used by
// host tests relayed through a bridge that must present the printer's
// real (ipp-vs-ipps, port-carrying) identity.
void JobStream::setAttrUri(const char *uri) {
    if (!uri)
        return;
    size_t n = std::strlen(uri);
    if (n == 0 || n >= sizeof(uri_))
        return;
    std::memcpy(uri_, uri, n + 1);
}

bool JobStream::connect() {
    if (connected_) {
        // Keep-alive connection from the previous page: the printer may
        // have closed it while idle (Epson/HP do after a few seconds).  A
        // dead socket must be replaced *before* the first byte, otherwise
        // the page is lost mid-stream.  Nothing is expected to arrive
        // between jobs, so a read is a pure liveness check.
        uint8_t b;
        int n = t_->read(t_, &b, 1);
        if (n == IW_EAGAIN || n > 0)
            return true;
        disconnect();
    }
    t_->tls = tls_ ? 1 : 0;
    if (t_->connect(t_, host_, port_) != IW_OK) {
        disconnect();
        return false;
    }
    connected_ = true;
    return true;
}

void JobStream::disconnect() {
    if (connected_ && t_ && t_->close)
        t_->close(t_);
    connected_ = false;
    len_ = off_ = 0;  // socket gone: buffered output is void
}

bool JobStream::appendRaw(const uint8_t *p, size_t n) {
    if (cap_ - off_ - len_ < n) {
        // Tail exhausted but bytes were already sent at the head: compact
        // the live window down first; only fail if the ring is truly full.
        if (off_ == 0)
            return false;
        std::memmove(ring_, ring_ + off_, len_);
        off_ = 0;
        if (cap_ - len_ < n)
            return false;
    }
    std::memcpy(ring_ + off_ + len_, p, n);
    len_ += n;
    return true;
}

bool JobStream::appendChunk(const uint8_t *p, size_t n) {
    if (n == 0 || n > 65535)
        return false;
    if (cap_ - off_ - len_ < n + 7) {
        if (off_ == 0)
            return false;
        std::memmove(ring_, ring_ + off_, len_);
        off_ = 0;
        if (cap_ - len_ < n + 7)
            return false;
    }
    size_t w = putHexChunk(ring_ + off_ + len_, n);
    std::memcpy(ring_ + off_ + len_ + w, p, n);
    len_ += w + n;
    ring_[off_ + len_++] = '\r';
    ring_[off_ + len_++] = '\n';
    return true;
}

size_t JobStream::drain() {
    size_t sent = 0;
    while (len_ > 0) {
        size_t space = t_->buf_space ? t_->buf_space(t_) : (1u << 20);
        if (space == 0)
            break;
        size_t n = len_ < space ? len_ : space;
        if (n > 4096)
            n = 4096;
        iw_err e = t_->write(t_, ring_ + off_, n);
        if (e == IW_OK) {
            off_ += n;
            len_ -= n;
            sent += n;
            if (len_ == 0)
                off_ = 0;
            continue;
        }
        if (e == IW_EAGAIN)
            break;
        disconnect();  // link error: buffered bytes lost with the socket
        break;
    }
    return sent;
}

JobStream::Result JobStream::page(BandPaper *band, const pwg::PageGeom &geom,
                                  size_t *bytesOut) {
    if (!band)
        return R_IDLE;
    if (!band->streamActive()) {
        if (!band->streamStart())
            return R_IDLE;
        headSent_ = bodyOpen_ = tailSent_ = false;
        encStarted_ = false;
        pageFailed_ = false;
        iw_http_resp_init(&resp_);
    }

    const int bpl = band->bytesPerLine();  // packed 1bpp per plane
    const bool color = geom.color;
    const int bpp = color ? 3 : 1;  // encoder pixel stride, bytes
    // The row handed to the encoder is wire pixels either way: widthPx
    // sgray_8 bytes for mono (expanded from the packed band row below),
    // widthPx srgb24 pixels for color.  PackBits expands at most 2x
    // (1-pixel runs encode to prefix+pixel), hence the 2*rowBytes sink.
    const size_t rowBytes = static_cast<size_t>(band->widthPx()) * bpp;
    // Scratch: [encoded ≤2*rowBytes][16][prev row][pixel expansion buf].
    const size_t encNeed = rowBytes * 4 + 16;
    const size_t rowCap = rowBytes * 2 + 32;
    if (bpl <= 0 || scratchCap_ < encNeed ||
        (color && band->planes() != 4)) {
        // Misconfiguration: cannot encode this geometry. Drain and fail.
        pageFailed_ = true;
    }

    // 1. Connect (lazily; the same connection serves all pages).
    if (!pageFailed_ && !headSent_ && !connect())
        pageFailed_ = true;

    // 2. HTTP head + IPP Print-Job prefix.
    if (!pageFailed_ && !headSent_) {
        if (cap_ - off_ - len_ < IW_IPP_REQ_MAX + 8 && (drain(), cap_ - off_ - len_ < IW_IPP_REQ_MAX + 8))
            return R_AGAIN;
        char req[IW_IPP_REQ_MAX];
        iw_ipp_params prm{uri_, user_, job_,
                                    static_cast<uint16_t>(reqId_++)};
        size_t n = iw_ipp_build_request(req, sizeof(req), path_, host_, port_,
                                        &prm);
        if (n == 0) {
            pageFailed_ = true;
        } else {
            // Split at the header/body boundary; head is raw, IPP is chunk 1.
            size_t split = 0;
            for (size_t i = 3; i < n; i++)
                if (req[i - 3] == '\r' && req[i - 2] == '\n' &&
                    req[i - 1] == '\r' && req[i] == '\n') {
                    split = i + 1;
                    break;
                }
            if (split == 0) {
                pageFailed_ = true;
            } else {
                appendRaw(reinterpret_cast<const uint8_t *>(req), split);
                appendChunk(reinterpret_cast<const uint8_t *>(req) + split,
                            n - split);
                headSent_ = true;
            }
        }
    }

    // 3. PWG sync + page header (scratch reused after this).
    if (!pageFailed_ && headSent_ && !bodyOpen_) {
        if (cap_ - off_ - len_ < pwg::kHeaderLen + 7 + 11 &&
            (drain(), cap_ - off_ - len_ < pwg::kHeaderLen + 7 + 11))
            return R_AGAIN;
        uint8_t sync[4];
        pwg::putSync(sync);
        appendChunk(sync, 4);
        pwg::buildPageHeader(scratch_, geom);
        appendChunk(scratch_, pwg::kHeaderLen);
        bodyOpen_ = true;
    }

    // 4. Rows: pop only when the ring provably fits the worst case.
    if (!pageFailed_ && bodyOpen_ && !tailSent_) {
        if (!encStarted_) {
            std::memset(scratch_, 0, encNeed);
            if (!enc_.begin(&sink_, static_cast<int>(rowBytes), bpp, scratch_))
                pageFailed_ = true;
            else
                encStarted_ = true;
        }
        // pxbuf holds the row handed to the encoder: expanded gray
        // pixels (mono) or composited srgb24 (color).  Blank rows are
        // all-paper, i.e. 0xFF — under sgray_8 paper is white, not 0.
        uint8_t *pxbuf = scratch_ + 3 * rowBytes + 16;
        while (!pageFailed_ && band->rowReady()) {
            if (off_ > 1024 && cap_ - off_ - len_ < rowCap) {
                std::memmove(ring_, ring_ + off_, len_);
                off_ = 0;
            }
            if (cap_ - off_ - len_ < rowCap) {
                drain();
                if (cap_ - off_ - len_ < rowCap) {
                    if (!connected_)
                        pageFailed_ = true;  // socket died mid-page
                    else
                        break;  // socket slow: keep row in band, retry later
                }
            }
            if (cap_ - off_ - len_ < rowCap) {
                pageFailed_ = true;
                break;
            }
            BandPaper::Row r;
            if (!band->nextRow(&r))
                break;
            if (!pageFailed_) {
                const uint8_t *pix;
                if (!color) {
                    if (r.blank)
                        std::memset(pxbuf, 0xFF, rowBytes);
                    else
                        expandGrayRow(r.data, bpl, band->widthPx(), pxbuf);
                    pix = pxbuf;
                } else if (r.blank) {
                    std::memset(pxbuf, 0xFF, rowBytes);
                    pix = pxbuf;
                } else {
                    BandPaper::compositeSrgb24(r.data, bpl, band->widthPx(),
                                               pxbuf);
                    pix = pxbuf;
                }
                if (!enc_.row(pix)) {
                    pageFailed_ = true;  // ring accounting bug; abort page
                    band->noteStreamed(1);
                    break;
                }
            }
            band->noteStreamed(1);
        }
        // Drain opportunistically between row batches.
        if (bytesOut)
            *bytesOut += drain();
        else
            drain();
        if (!band->pageDone())
            return R_AGAIN;  // more ink or more socket progress needed; a
                             // failed page keeps draining in step 5
    }

    // 5. Failed page: drain remaining band rows without encoding.
    if (pageFailed_) {
        while (band->rowReady()) {
            BandPaper::Row r;
            if (band->nextRow(&r))
                band->noteStreamed(1);
        }
        if (!band->pageDone())
            return R_AGAIN;  // streamer still catching up to page end
        disconnect();
        band->streamEnd();
        pagesFailed_++;
        return R_DROP;
    }

    // 6. Tail chunk + response.
    while (!tailSent_) {
        if (cap_ - off_ - len_ < rowCap && (drain(), cap_ - off_ - len_ < rowCap))
            return R_AGAIN;
        if (!enc_.flush()) {
            pageFailed_ = true;
            break;
        }
        static const uint8_t kTerm[5] = {'0', '\r', '\n', '\r', '\n'};
        appendRaw(kTerm, 5);
        tailSent_ = true;
    }
    if (pageFailed_) {
        disconnect();
        band->streamEnd();
        pagesFailed_++;
        return R_DROP;
    }

    // Drain + read the reply.
    for (;;) {
        if (bytesOut)
            *bytesOut += drain();
        else
            drain();
        if (!connected_) {  // socket reset during tail drain
            band->streamEnd();
            pagesFailed_++;
            return R_DROP;
        }
        if (len_ > 0)
            return R_AGAIN;  // keep pushing before reading
        uint8_t buf[64];
        int n = t_->read(t_, buf, sizeof(buf));
        if (n == 0) {  // clean EOF without a full reply
            disconnect();
            band->streamEnd();
            pagesFailed_++;
            return R_DROP;
        }
        if (n < 0) {
            if (n == IW_EAGAIN)
                return R_AGAIN;
            disconnect();
            band->streamEnd();
            pagesFailed_++;
            return R_DROP;
        }
        for (int i = 0; i < n && !resp_.complete; i++)
            if (iw_http_resp_byte(&resp_, buf[i]) != IW_OK) {
                pageFailed_ = true;
                break;
            }
        if (pageFailed_) {
            disconnect();
            band->streamEnd();
            pagesFailed_++;
            return R_DROP;
        }
        if (resp_.complete)
            break;
    }

    band->streamEnd();
    if (resp_.close)
        disconnect();  // honor Connection: close; next page reconnects
    // HTTP 200 can still hide an IPP rejection (the EPSON's canned
    // 0x0408 arrives behind exactly that).  RFC 8011 4.1.10: 0x0100..0x01ff
    // are successful-ignored/subscribed -- the job was accepted -- so the
    // whole 0x00xx/0x01xx band counts; only 0x02xx+ is an error.
    if (resp_.ok && resp_.ippStatus < 0x0200) {
        pagesSent_++;
        return R_DONE;
    }
    pagesFailed_++;
    // Rejected job (HTTP 4xx/5xx): keep the connection; CUPS survives it.
    return R_DROP;
}
