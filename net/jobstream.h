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
 * page (the plan's job model: the Apple II's form feed ends a job).
 * When the caller passes a clock, a page is not started until the
 * printer reports idle: an ET-4850 keeps one sheet in flight and
 * replaces the single queued job, so a long listing used to come out
 * as the first page, one page from the middle, and the last page.
 * A connect failure before the first byte does not drop the page; it
 * is retried.  Once rows have been handed to the socket, a dead link
 * still drains and drops the rest of that page so the Apple II cannot
 * wedge on a printer that never answers.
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
    // nowUs: firmware passes time_us_64().  Nonzero arms the idle gate
    // between pages (see the file comment).  0, the host-test default,
    // sends the next page as soon as the previous reply is in.
    Result page(BandPaper *band, const pwg::PageGeom &geom,
                size_t *bytesOut = nullptr, int64_t nowUs = 0);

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
    // Get-Printer-Attributes / printer-state, non-blocking.  R_AGAIN:
    // still waiting (caller must not start the page).  R_DONE: idle,
    // stopped, attribute absent, or the wait gave up.
    Result waitUntilIdle();
    bool sendStateQuery();
    void noteQueryByte(uint8_t b);
    void armIdleWait();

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

    int64_t nowUs_ = 0;
    // After a page is accepted, hold the next one until the printer is
    // idle.  The band keeps that page's rows (the Apple II stalls on
    // TDRE); nothing is dropped while we wait.
    bool waitIdle_ = false;
    bool querySent_ = false;
    int64_t nextPollUs_ = 0;
    int64_t waitSinceUs_ = 0;
    iw_http_resp queryResp_{};
    int stateValue_ = -1;     // printer-state enum, -1 if not seen
    int stateMatch_ = 0;      // bytes matched of "printer-state"
    int stateGot_ = 0;        // bytes collected after the name
    uint8_t stateTail_[6]{};
    char jobName_[16]{};
};

#endif  // __cplusplus
#endif
