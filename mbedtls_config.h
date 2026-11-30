/* mbedTLS configuration for iw-pico: a TLS 1.2 *client* used to talk IPPS
 * to printers (lwIP altcp_tls_mbedtls, SDK pico_lwip_mbedtls).
 *
 * The SDK's pico_mbedtls_config.h includes this file by its bare name; the
 * firmware target puts the project root on the include path.  Firmware
 * builds only; host tests never see it.
 *
 * Choices:
 *  - TLS 1.2 only.  Every printer that insists on TLS speaks 1.2 (Epson,
 *    HP, Brother, Canon, Xerox all negotiate ECDHE-RSA-AES*-GCM-SHA256 or
 *    close to it).  TLS 1.3 would pull in PSA crypto (+~30 KB RAM/flash).
 *  - Key exchange: ECDHE-RSA (what printers actually pick), ECDHE-ECDSA,
 *    and static RSA for old firmware.  Ciphers: AES-GCM and AES-CBC.
 *  - No certificate chain is configured (printers are self-signed), the
 *    peer is not authenticated -- see ALTCP_MBEDTLS_AUTHMODE in lwipopts.h.
 *  - RAM: the record buffers dominate.  OUT stays small (we send ~2 KB
 *    records); IN keeps the 16 KB maximum because a peer may legally send
 *    one large handshake record (Certificate) and a smaller IN buffer
 *    would reject it.  Measured cost is reported by the build (see
 *    docs/apple2-guide.md "TLS memory"). */
#ifndef IW_MBEDTLS_CONFIG_H
#define IW_MBEDTLS_CONFIG_H

/* Workaround for some mbedtls source files using INT_MAX without limits.h */
#include <limits.h>

#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT

#define MBEDTLS_SSL_OUT_CONTENT_LEN    2048

#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_PLATFORM_MS_TIME_ALT

/* Elliptic curves printers offer. */
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_SECP521R1_ENABLED
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED
/* Significantly speeds up P-256/384/521 on a 32-bit core. */
#define MBEDTLS_ECP_NIST_OPTIM

/* TLS 1.2 */
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_RSA_ENABLED
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#define MBEDTLS_SSL_ENCRYPT_THEN_MAC
#define MBEDTLS_SSL_SERVER_NAME_INDICATION

/* Ciphers and hashes */
#define MBEDTLS_CIPHER_MODE_CBC
#define MBEDTLS_AES_C
#define MBEDTLS_AES_FEWER_TABLES
#define MBEDTLS_GCM_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_MD_C
#define MBEDTLS_MD5_C
#define MBEDTLS_SHA1_C
#define MBEDTLS_SHA224_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA256_SMALLER
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C

/* Public key / bignum */
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_ECP_C
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_PKCS5_C
#define MBEDTLS_OID_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C

/* Random and platform */
#define MBEDTLS_CTR_DRBG_C
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_ERROR_C

/* SSL / X.509 (client; the lwIP glue references the server symbols) */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_SRV_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_USE_C
#define MBEDTLS_PEM_PARSE_C
#define MBEDTLS_BASE64_C

#endif /* IW_MBEDTLS_CONFIG_H */
