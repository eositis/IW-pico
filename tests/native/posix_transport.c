#include "posix_transport.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

typedef struct {
    int fd;
} PosixT;

static iw_err p_connect(iw_transport *t, const char *host, uint16_t port) {
    PosixT *p = (PosixT *)t->ctx;
    if (p->fd >= 0)
        close(p->fd);
    struct addrinfo hints, *res = NULL;
    char service[8];
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(service, sizeof(service), "%u", port);
    if (getaddrinfo(host, service, &hints, &res) != 0 || !res)
        return IW_ECONN;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        freeaddrinfo(res);
        return IW_ECONN;
    }
    struct timeval tv = {3, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    tv.tv_sec = 5;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        close(fd);
        freeaddrinfo(res);
        return IW_ECONN;
    }
    freeaddrinfo(res);
    p->fd = fd;
    return IW_OK;
}

static size_t p_space(iw_transport *t) {
    (void)t;
    return (size_t)1 << 30;  // blocking sends: always "accepts"
}

static iw_err p_write(iw_transport *t, const uint8_t *data, size_t len) {
    PosixT *p = (PosixT *)t->ctx;
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(p->fd, data + off, len - off, 0);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EINTR))
            continue;
        return IW_ECONN;  // timeout/reset: treat as link failure
    }
    return IW_OK;
}

static int p_read(iw_transport *t, uint8_t *buf, size_t cap) {
    PosixT *p = (PosixT *)t->ctx;
    struct pollfd pf = {p->fd, POLLIN, 0};
    int pr = poll(&pf, 1, 0);
    if (pr == 0)
        return IW_EAGAIN;
    if (pr < 0)
        return IW_EIO;
    ssize_t n = recv(p->fd, buf, cap, 0);
    if (n == 0)
        return 0;  // EOF
    if (n < 0)
        return errno == EINTR ? IW_EAGAIN : IW_ECONN;
    return (int)n;
}

static void p_close(iw_transport *t) {
    PosixT *p = (PosixT *)t->ctx;
    if (p->fd >= 0) {
        close(p->fd);
        p->fd = -1;
    }
}

void iw_posix_transport_init(iw_transport *t) {
    static PosixT inst = {-1};
    memset(t, 0, sizeof(*t));
    t->ctx = &inst;
    t->connect = p_connect;
    t->buf_space = p_space;
    t->write = p_write;
    t->read = p_read;
    t->close = p_close;
}
