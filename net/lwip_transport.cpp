/* iw_transport over lwIP raw TCP (see lwip_transport.h for the model).
 *
 * Locking discipline: everything touching a tcp_pcb or a slot's shared
 * flags happens either inside cyw43_arch_lwip_begin()/end() (main loop)
 * or inside an lwIP callback, which the threadsafe-background helper runs
 * with the same lock held from the core-0 Alarm IRQ.  The wait loops never
 * hold the lock across sleep_ms(), so the helper keeps servicing the
 * stack while we block. */

#include "net/lwip_transport.h"

#include <cstring>

#include "hardware/watchdog.h"
#include "pico/cyw43_arch.h"
#include "pico/time.h"

#include "lwip/dns.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/tcp.h"

namespace {

constexpr uint32_t kDnsBudgetMs = 2000;
constexpr uint32_t kConnBudgetMs = 2000;
constexpr size_t kRxRingCap = 4096; /* >= one full response burst */

struct Slot;

/* Callbacks (Alarm IRQ context, async lock held). */
static err_t connected_cb(void *arg, struct tcp_pcb *pcb, err_t err);
static void err_cb(void *arg, err_t err);
static err_t recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p,
                     err_t err);

/* Transport entry points. */
static iw_err t_connect(iw_transport *t, const char *host, uint16_t port);
static size_t t_buf_space(iw_transport *t);
static iw_err t_write(iw_transport *t, const uint8_t *data, size_t len);
static int t_read(iw_transport *t, uint8_t *buf, size_t cap);
static void t_close(iw_transport *t);

constexpr iw_transport make_iface() {
    iw_transport t = {};
    t.ctx = nullptr;
    t.connect = t_connect;
    t.buf_space = t_buf_space;
    t.write = t_write;
    t.read = t_read;
    t.close = t_close;
    return t;
}

struct Slot {
    iw_transport iface;
    bool inUse;
    struct tcp_pcb *pcb;
    volatile bool connected;
    volatile bool eof;     /* peer closed (clean or reset) */
    volatile bool dead;    /* pcb gone; connected == false too */
    uint8_t rx[kRxRingCap];
    volatile uint16_t rxHead;
    volatile uint16_t rxLen;
};

Slot g_slots[2] = {
    {make_iface(), false, nullptr, false, false, false, {}, 0, 0},
    {make_iface(), false, nullptr, false, false, false, {}, 0, 0},
};

/* ------------------------------------------------------------------ */

void slot_reset(Slot *s) {
    s->pcb = nullptr;
    s->connected = false;
    s->eof = false;
    s->dead = false;
    s->rxHead = 0;
    s->rxLen = 0;
}

err_t connected_cb(void *arg, struct tcp_pcb *pcb, err_t err) {
    Slot *s = static_cast<Slot *>(arg);
    if (err == ERR_OK) {
        tcp_arg(pcb, s);
        tcp_recv(pcb, recv_cb);
        tcp_err(pcb, err_cb);
        tcp_nagle_disable(pcb); /* bulk upload, want full segments out now */
        s->eof = false;
        s->dead = false;
        s->rxHead = 0;
        s->rxLen = 0;
        s->connected = true;
        return ERR_OK;
    }
    /* lwIP frees the pcb on a failed connect. */
    s->pcb = nullptr;
    s->dead = true;
    s->connected = false;
    return err;
}

void err_cb(void *arg, err_t err) {
    (void)err;
    Slot *s = static_cast<Slot *>(arg);
    /* The pcb has been freed by lwIP; it must not be touched again. */
    s->pcb = nullptr;
    s->connected = false;
    s->eof = true;
    s->dead = true;
}

err_t recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    Slot *s = static_cast<Slot *>(arg);
    if (err != ERR_OK) {
        s->eof = true;
        s->dead = true;
        s->connected = false;
        if (p != nullptr) pbuf_free(p);
        return err;
    }
    if (p == nullptr) { /* FIN: clean EOF from peer */
        s->eof = true;
        s->connected = false;
        return ERR_OK;
    }
    if (s->rxLen + p->tot_len > kRxRingCap)
        return ERR_MEM; /* defer; lwIP requeues and the window throttles the peer */
    /* Ring-copy the chain piecewise; rxLen + tot_len <= cap was checked,
     * so each pbuf wraps the ring end at most once. */
    for (struct pbuf *q = p; q != nullptr; q = q->next) {
        for (uint16_t qo = 0; qo < q->len;) {
            uint16_t tail = (uint16_t)((s->rxHead + s->rxLen) % kRxRingCap);
            uint16_t run = (uint16_t)(kRxRingCap - tail);
            uint16_t n = (uint16_t)(q->len - qo);
            if (n > run) n = run;
            memcpy(&s->rx[tail], (const uint8_t *)q->payload + qo, n);
            qo = (uint16_t)(qo + n);
            s->rxLen = (uint16_t)(s->rxLen + n);
        }
    }
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

/* ------------------------------------------------------------------ */

/* Resolve host; returns true and fills *addr on success. Blocks with a
 * bounded budget, never holding the async lock while sleeping. */
bool resolve(const char *host, ip4_addr_t *addr) {
    cyw43_arch_lwip_begin();
    bool ok = ip4addr_aton(host, addr) != 0;
    cyw43_arch_lwip_end();
    if (ok) return true;

    absolute_time_t deadline =
        make_timeout_time_ms(kDnsBudgetMs);
    for (;;) {
        cyw43_arch_lwip_begin();
        err_t rc = dns_gethostbyname(host, addr, nullptr, nullptr);
        cyw43_arch_lwip_end();
        if (rc == ERR_OK) return true; /* cached; addr filled */
        if (rc != ERR_INPROGRESS) return false; /* no dns server, bad name */
        if (time_reached(deadline)) return false;
        sleep_ms(5);
        watchdog_update();
    }
}

iw_err t_connect(iw_transport *t, const char *host, uint16_t port) {
    Slot *s = reinterpret_cast<Slot *>(t);
    t_close(t); /* drop any stale connection on this slot */

    ip4_addr_t addr;
    if (!resolve(host, &addr)) return IW_ECONN;

    cyw43_arch_lwip_begin();
    struct tcp_pcb *pcb = tcp_new();
    if (pcb == nullptr) {
        cyw43_arch_lwip_end();
        return IW_EMEM;
    }
    tcp_arg(pcb, s);
    err_t rc = tcp_connect(pcb, &addr, port, connected_cb);
    if (rc != ERR_OK) {
        tcp_abort(pcb);
        s->pcb = nullptr;
        cyw43_arch_lwip_end();
        return IW_ECONN;
    }
    s->pcb = pcb;
    cyw43_arch_lwip_end();

    absolute_time_t deadline = make_timeout_time_ms(kConnBudgetMs);
    for (;;) {
        cyw43_arch_lwip_begin();
        bool done = s->connected || s->dead;
        cyw43_arch_lwip_end();
        if (done) break;
        if (time_reached(deadline)) break;
        sleep_ms(2);
        watchdog_update();
    }

    cyw43_arch_lwip_begin();
    if (s->connected) {
        cyw43_arch_lwip_end();
        return IW_OK;
    }
    if (s->pcb != nullptr) { /* timeout with handshake still pending */
        tcp_abort(s->pcb);
        s->pcb = nullptr;
    }
    s->dead = true;
    cyw43_arch_lwip_end();
    return IW_ECONN;
}

size_t t_buf_space(iw_transport *t) {
    Slot *s = reinterpret_cast<Slot *>(t);
    cyw43_arch_lwip_begin();
    size_t n = (s->connected && s->pcb != nullptr) ? tcp_sndbuf(s->pcb) : 0;
    cyw43_arch_lwip_end();
    return n;
}

iw_err t_write(iw_transport *t, const uint8_t *data, size_t len) {
    Slot *s = reinterpret_cast<Slot *>(t);
    cyw43_arch_lwip_begin();
    if (!s->connected || s->pcb == nullptr) {
        cyw43_arch_lwip_end();
        return IW_ECONN;
    }
    if (len == 0) {
        cyw43_arch_lwip_end();
        return IW_OK;
    }
    if ((size_t)tcp_sndbuf(s->pcb) < len) {
        cyw43_arch_lwip_end();
        return IW_EAGAIN; /* all-or-nothing, nothing taken */
    }
    err_t rc = tcp_write(s->pcb, data, (u16_t)len, TCP_WRITE_FLAG_COPY);
    if (rc != ERR_OK) { /* segment pool exhausted for now */
        cyw43_arch_lwip_end();
        return IW_EAGAIN;
    }
    tcp_output(s->pcb);
    cyw43_arch_lwip_end();
    return IW_OK;
}

int t_read(iw_transport *t, uint8_t *buf, size_t cap) {
    Slot *s = reinterpret_cast<Slot *>(t);
    cyw43_arch_lwip_begin();
    if (s->rxLen == 0) {
        int r = s->eof ? 0 : (s->connected ? (int)IW_EAGAIN : (int)IW_ECONN);
        cyw43_arch_lwip_end();
        return r;
    }
    size_t n = s->rxLen < cap ? s->rxLen : cap;
    uint16_t tail = s->rxHead;
    uint16_t first = (uint16_t)(kRxRingCap - tail);
    if (first > n) first = (uint16_t)n;
    memcpy(buf, &s->rx[tail], first);
    if (n > first) memcpy(buf + first, &s->rx[0], n - first);
    s->rxHead = (uint16_t)((s->rxHead + n) % kRxRingCap);
    s->rxLen = (uint16_t)(s->rxLen - n);
    cyw43_arch_lwip_end();
    return (int)n;
}

void t_close(iw_transport *t) {
    Slot *s = reinterpret_cast<Slot *>(t);
    cyw43_arch_lwip_begin();
    if (s->pcb != nullptr) {
        struct tcp_pcb *pcb = s->pcb;
        s->pcb = nullptr;
        tcp_arg(pcb, nullptr);
        tcp_recv(pcb, nullptr);
        tcp_err(pcb, nullptr);
        if (tcp_close(pcb) != ERR_OK) tcp_abort(pcb); /* unread rx: RST */
    }
    s->connected = false;
    s->eof = false;
    s->dead = false;
    s->rxHead = 0;
    s->rxLen = 0;
    cyw43_arch_lwip_end();
}

} /* namespace */

/* ------------------------------------------------------------------ */

extern "C" iw_transport *iw_lwip_acquire(void) {
    for (Slot &s : g_slots) {
        if (!s.inUse) {
            s.inUse = true;
            slot_reset(&s);
            s.iface.ctx = &s;
            return &s.iface;
        }
    }
    return nullptr;
}

extern "C" void iw_lwip_release(iw_transport *t) {
    if (t == nullptr) return;
    Slot *s = static_cast<Slot *>(t->ctx);
    t_close(t);
    s->inUse = false;
}

extern "C" int iw_lwip_net_ready(void) {
    /* The cyw43 netif exists only while associated; a usable IPv4 needs a
     * completed DHCP round (or the applied static config). */
    struct netif *n = netif_default;
    return n != nullptr && !ip4_addr_isany(netif_ip4_addr(n));
}

extern "C" void iw_lwip_close_all(void) {
    for (Slot &s : g_slots)
        if (s.inUse) t_close(&s.iface); /* idle slots cannot hold pcbs */
}
