#ifndef IW_NET_JOBSTREAM_H
#define IW_NET_JOBSTREAM_H

#include <stddef.h>
#include <stdint.h>

#include "iwcore/bandpaper.hpp"
#include "net/http_ipp.h"
#include "net/transport.h"
#include "raster/pwg.hpp"

#ifdef __cplusplus

/*
 * Streams closed BandPaper pages to an IPP printer, one Print-Job per
 * page (the plan's job model: the Apple II's form feed ends a job). All
 * pages share one persistent HTTP connection; on transport failure the
 * remainder of the in-flight page is drained and dropped, the connection
 * is re-established for the next page, and the streamer keeps running --
 * a dead printer must never wedge the Apple II.
 *
 * Everything is non-blocking against the transport and allocation-free:
 * output lands in a fixed linear FIFO ring (the only buffer that has to
 * survive stalls); rows are popped from BandPaper only when the ring can
 * provably hold their worst-case encoding, so a row, once popped, is
 * always committed and noteStreamed in the same step.
 */
class JobStream {
  public:
    enum Result {
        R_DONE,    // page finished and printer replied 2xx
        R_DROP,    // page failed (link down/timeout/HTTP error); dropped
        R_AGAIN,   // need more ink or more network progress; call again
        R_IDLE     // nothing queued
    };

    JobStream() = default;

    // scratch: >= RowEncoder::scratchBytes(maxBytesPerLine) bytes, kept
    // by the caller for the lifetime of the JobStream.
    bool begin(iw_transport *t, const char *ippUri, uint8_t *ring,
               size_t ringCap, uint8_t *scratch, size_t scratchCap);

    // Override only the printer-uri attribute on the wire (dial target
    // stays as configured).  Used when a relay/bridge must present the
    // printer's true identity — the EPSON rejects a mismatched URI.
    void setAttrUri(const char *uri);

    // Switch the connection between plain IPP and IPPS (TLS).  Drops any
    // open connection and rewrites the printer-uri attribute to the
    // matching scheme (ipp:// <-> ipps://, same host:port/path), which is
    // what a printer expects to see on a TLS connection.  begin() derives
    // the initial mode from the configured URI's scheme.
    void setTls(bool on);
    bool tls() const { return tls_; }

    // Drive one queued page to completion. Returns immediately when no
    // page is queued (R_IDLE). Call repeatedly; bytesOut (optional)
    // accumulates bytes handed to the transport.
    Result page(BandPaper *band, const pwg::PageGeom &geom,
                size_t *bytesOut = nullptr);

    bool connected() const { return connected_; }
    // Close the connection (e.g. to free a TLS session's RAM).  Only call
    // between pages: an in-flight page would be dropped.
    void release() { disconnect(); }
    uint32_t pagesSent() const { return pagesSent_; }
    uint32_t pagesFailed() const { return pagesFailed_; }
    uint16_t lastStatus() const { return resp_.status; }
    uint16_t lastIppStatus() const { return resp_.ippStatus; }
    // Bytes still buffered for the socket (diagnostics/backpressure).
    size_t ringPending() const { return len_; }

    void setIdentity(const char *user, const char *jobName) {
        user_ = user;
        job_ = jobName;
    }

  private:
    // Sink adapter: each encoder write becomes one HTTP chunk in the ring.
    class RingSink : public pwg::RowEncoder::Sink {
      public:
        explicit RingSink(JobStream *js) : js_(js) {}
        bool write(const uint8_t *data, size_t len) override;

      private:
        JobStream *js_;
    };

    bool connect();
    void disconnect();
    bool appendRaw(const uint8_t *p, size_t n);   // assumes capacity
    bool appendChunk(const uint8_t *p, size_t n); // atomic chunk frame
    size_t drain();                               // -> bytes sent to net
    bool tailAndReply(BandPaper *band, size_t *bytesOut, Result *out);

    iw_transport *t_ = nullptr;
    char host_[64];
    char path_[96];
    char uri_[192];
    uint16_t port_ = 631;
    bool tls_ = false;
    const char *user_ = nullptr;
    const char *job_ = nullptr;
    uint32_t reqId_ = 1;

    uint8_t *ring_ = nullptr;
    size_t cap_ = 0;
    size_t off_ = 0, len_ = 0;

    uint8_t *scratch_ = nullptr;
    size_t scratchCap_ = 0;
    pwg::RowEncoder enc_;
    RingSink sink_{this};
    bool encStarted_ = false;

    bool connected_ = false;
    bool pageFailed_ = false;
    bool headSent_ = false, bodyOpen_ = false, tailSent_ = false;
    iw_http_resp resp_;

    uint32_t pagesSent_ = 0;
    uint32_t pagesFailed_ = 0;
};

#endif  // __cplusplus
#endif
