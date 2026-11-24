#include "net/jobstream.h"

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
    return true;
}

bool JobStream::connect() {
    if (connected_)
        return true;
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

    const int bpl = band->bytesPerLine();
    const bool color = geom.color;
    const int bpp = color ? 3 : 1;
    // A mono row is bpl packed bytes; a color row is widthPx srgb24
    // pixels.  PackBits expands at most 2x (1-pixel runs encode to
    // prefix+pixel), hence the 2*bpl+8 encoded sink and the rowCap below.
    const size_t rowBytes =
        color ? static_cast<size_t>(band->widthPx()) * 3
              : static_cast<size_t>(bpl);
    // Scratch: [encoded ≤2*rowBytes][16][prev row][white row][px buf].
    // Mono only uses through [prev] plus a zero row in [white].
    const size_t encNeed = rowBytes * 5 + 32;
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
        // Blank-row stand-ins live past [prev]; pxbuf is the composite
        // target for color rows.  Mono blank = all-zero (paper); color
        // blank = all-white, filled into pxbuf on demand below.
        const uint8_t *blankRow = scratch_ + 3 * rowBytes + 16;
        uint8_t *pxbuf = scratch_ + 4 * rowBytes + 16;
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
                    pix = r.blank ? blankRow : r.data;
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
    if (resp_.ok) {
        pagesSent_++;
        return R_DONE;
    }
    pagesFailed_++;
    // Rejected job (HTTP 4xx/5xx): keep the connection; CUPS survives it.
    return R_DROP;
}
