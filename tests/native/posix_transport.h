#ifndef IW_TESTS_POSIX_TRANSPORT_H
#define IW_TESTS_POSIX_TRANSPORT_H

#include "net/transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Blocking-socket iw_transport for the host tests. connect() sets a
 * 3 s connect timeout; reads time out after 5 s (IW_ETMO). buf_space is
 * reported as unlimited and write() sends everything (the mock drains as
 * fast as we produce); a send failure maps to IW_ECONN. */
void iw_posix_transport_init(iw_transport *t);

#ifdef __cplusplus
}
#endif
#endif
