/* lwIP configuration for iw-pico firmware builds (NO_SYS=1 raw API over
 * pico_cyw43_arch_lwip_threadsafe_background).
 *
 * Lives at the project root because the firmware target puts the root on
 * its include path and lwIP includes this file as a bare "lwipopts.h".
 * It applies only to firmware builds; host tests never see it.
 *
 * Sizing notes (RP2350, 520 KB SRAM, ~261 KB already committed to band
 * paper + statics): every pool here is one lwIP-internal structure at a
 * time.  The printer protocol needs exactly one TCP connection at a time
 * (Get-Printer-Attributes probe may hold a second, briefly), and our
 * responses are tiny compared to our uploads, so windows are asymmetric
 * on purpose. */
#ifndef IW_LWIPOPTS_H
#define IW_LWIPOPTS_H

#define NO_SYS                      1
/* Raw API only: the netconn/socket sequential layers require NO_SYS=0. */
#define LWIP_NETCONN                0
#define LWIP_SOCKET                 0
#define SYS_LIGHTWEIGHT_PROT        1
#define LWIP_TIMERS                 1   /* driven by lwip_nosys via async_context */

/* Protocols: IPv4 only, ARP/Ethernet for the cyw43 netif, UDP for
 * DHCP + DNS + the mDNS browse socket. IGMP is on so that socket can
 * join 224.0.0.251. IPv6 stays off. LWIP_DNS_SUPPORT_MDNS_QUERIES stays
 * unset: hostname lookups still go to the configured resolver. */
#define LWIP_IPV4                   1
#define LWIP_IPV6                   0
#define LWIP_ARP                    1
#define LWIP_ETHERNET               1
#define LWIP_ICMP                   1
#define LWIP_RAW                    0
#define LWIP_UDP                    1
#define LWIP_TCP                    1
#define LWIP_DHCP                   1
#define LWIP_DNS                    1
#define LWIP_IGMP                   1
/* Responder is on so mdns_search_service can run. We do not register a
 * service: the card answers iw-pico.local and does not advertise IPP.
 * MDNS_MAX_SERVICES (1) and MDNS_MAX_REQUESTS (2) stay at the lwIP
 * defaults; browses of _ipp and _ipps run one after another. */
#define LWIP_MDNS_RESPONDER         1
/* Slot where mdns_resp_add_netif stores its host struct. */
#define LWIP_NUM_NETIF_CLIENT_DATA  1
#define LWIP_AUTOIP                 0
#define LWIP_ACD                    0
/* lwIP 2.2 defaults this to LWIP_DHCP, which drags in the ACD module for
 * address-conflict probes; a home printer with DHCP or a static ip does
 * not need it and it breaks the struct dhcp layout otherwise. */
#define LWIP_DHCP_DOES_ACD_CHECK    0

#define LWIP_NETIF_HOSTNAME         1
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LINK_CALLBACK    1
#define LWIP_SO_LINGER              0

/* Memory: heap for pbuf payloads + memp for the small fixed pools. */
#define MEM_ALIGNMENT               4
#define MEM_SIZE                    (24 * 1024)
#define MEMP_NUM_PBUF               8
#define PBUF_POOL_SIZE              12
#define MEMP_NUM_NETBUF             0
#define MEMP_NUM_NETCONN            0
#define MEMP_NUM_TCPIP_MSG_API      0
#define MEMP_NUM_TCPIP_MSG_INPKT    0
/* DHCP, DNS, IGMP and the mDNS probe each take a timeout slot. */
#define MEMP_NUM_SYS_TIMEOUT        12

/* TCP: one bulk upload + one short probe.  Send buffer sized to cover the
 * 8 KB JobStream scratch in one call plus headroom for in-flight segments;
 * receive window small (IPP replies are a few KB). */
#define TCP_MSS                     1460
#define TCP_SND_BUF                 (8 * TCP_MSS)
#define TCP_SND_QUEUELEN            (4 * TCP_SND_BUF / TCP_MSS)
/* TLS note: mbedTLS credits the receive window back only once a whole
 * record is decoded, so TCP_WND bounds the largest peer record we can take
 * (printers keep handshake records under ~6 KB). */
#define TCP_WND                     (6 * TCP_MSS)
#define TCP_LISTEN_BACKLOG          0
#define MEMP_NUM_TCP_PCB            3
#define MEMP_NUM_TCP_PCB_LISTEN     1
#define MEMP_NUM_TCP_SEG            32
/* DHCP, DNS, and the mDNS PCB (port 5353). */
#define MEMP_NUM_UDP_PCB            5
#define IP_REASSEMBLY               0
#define IP_FRAG                     0

#define MEMP_NUM_DNS_TABLE_ENTRY    4

/* altcp: every connection goes through the altcp layer so the same code
 * serves plain IPP and IPPS (TLS-only printers answer plain IPP with
 * 426 Upgrade Required).  The TLS client is mbedTLS via the SDK glue. */
#define LWIP_ALTCP                  1
#define LWIP_ALTCP_TLS              1
#define LWIP_ALTCP_TLS_MBEDTLS      1
#define MEMP_NUM_ALTCP_PCB          MEMP_NUM_TCP_PCB
/* Printers ship self-signed certificates; there is no CA to check against.
 * OPTIONAL = handshake proceeds when verification fails.  The link is
 * encrypted but the printer's identity is NOT authenticated. */
#define ALTCP_MBEDTLS_AUTHMODE      MBEDTLS_SSL_VERIFY_OPTIONAL

/* No errno plumbing, no stats, no debug on the device. */
#define LWIP_STATS                  0
#define LWIP_PROVIDE_ERRNO          0
#define LWIP_DEBUG                  0
#define LWIP_ERRNO_INCLUDE          0
#define LWIP_TIMEVAL_PRIVATE        1

/* assert() from lwIP maps to the pico assert via arch/cc.h */
#define LWIP_ASSERT_CORE_LOCKED()   ((void)0)
#define LWIP_MARK_TCPIP_THREAD()    ((void)0)

#endif /* IW_LWIPOPTS_H */
