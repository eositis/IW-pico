/* iw_transport over lwIP raw TCP for the RP2350 firmware (cyw43 +
 * pico_cyw43_arch_lwip_threadsafe_background).
 *
 * NOT compiled on the host: the host test suite binds iw_transport to a
 * POSIX socket instead (tests/native).  Firmware-only, C++ implementation
 * behind a C interface.
 *
 * Threading model: lwIP runs in NO_SYS mode; the pico async_context
 * helper services it from an Alarm IRQ on core 0 whenever the async lock
 * is free.  Every call into lwIP from the main loop is bracketed with
 * cyw43_arch_lwip_begin/end, exactly like callbacks run "locked" by
 * construction.  connect() is the only call that can take longer than a
 * moment (bounded: ~2 s DNS + ~2 s TCP) and it feeds the watchdog while
 * waiting; the Apple II side just sees TDRE drop, which is backpressure.
 */
#ifndef IW_LWIP_TRANSPORT_H
#define IW_LWIP_TRANSPORT_H

#include "net/transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Two static slots: the job stream holds one for as long as it keeps a
 * connection; the console `test` command borrows the other.  Returns NULL
 * when both are in use.  Release returns the slot to the pool (and closes
 * any open connection). */
iw_transport *iw_lwip_acquire(void);
void iw_lwip_release(iw_transport *t);

/* Cheap link check: true when the STA netif is up with a usable IPv4.
 * The main loop uses it to avoid a connect timeout every loop iteration
 * while the radio is associated but the printer is unreachable, and to
 * avoid pointless connect attempts with no association at all. */
int iw_lwip_net_ready(void);

/* Optional callback run (outside the lwIP lock, never nested) every few
 * milliseconds while a DNS lookup or TCP/TLS connect is waiting.  The main
 * loop uses it to keep draining the Apple II so a multi-second TLS
 * handshake does not stall the serial port long enough for the host
 * program to time out.  NULL clears it. */
void iw_lwip_set_wait_hook(void (*fn)(void));

/* Close any connection held by any slot, in-use or not.  Call before
 * cyw43_arch_deinit() so no pcbs survive the netif's death. */
void iw_lwip_close_all(void);

#ifdef __cplusplus
}
#endif
#endif /* IW_LWIP_TRANSPORT_H */
