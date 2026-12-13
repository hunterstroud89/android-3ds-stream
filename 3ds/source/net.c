#include "app.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static u32 *SOC_buffer = NULL;
static int g_sock = -1;
static bool g_soc_owned = false;
static uint8_t g_rx[A3DS_HEADER_SIZE + 65536];
static uint32_t g_rx_len = 0;

Result net_init(void) {
    if (SOC_buffer)
        return 0;
    SOC_buffer = (u32 *)memalign(0x1000, 0x100000);
    if (!SOC_buffer)
        return -1;
    Result ret = socInit(SOC_buffer, 0x100000);
    if (R_FAILED(ret)) {
        free(SOC_buffer);
        SOC_buffer = NULL;
        return ret;
    }
    g_soc_owned = true;
    return 0;
}

void net_exit(void) {
    net_disconnect();
    if (g_soc_owned) {
        socExit();
        g_soc_owned = false;
    }
    if (SOC_buffer) {
        free(SOC_buffer);
        SOC_buffer = NULL;
    }
}

static void set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

Result net_connect(const char *host, uint16_t port) {
    net_disconnect();
    g_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (g_sock < 0)
        return -1;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_aton(host, &addr.sin_addr) == 0) {
        /* try numeric only for v0.1 — DNS via getaddrinfo later */
        close(g_sock);
        g_sock = -1;
        return -2;
    }

    /* Non-blocking connect.
     *
     * On 3DS (soc:u) neither select()/poll() nor getsockopt(SO_ERROR) can be
     * trusted to report the result of a non-blocking connect: poll may return
     * immediately or sit out the whole timeout, and SO_ERROR reports
     * -EINPROGRESS even after the socket is connected.  What does work is
     * calling connect() again: it fails with EISCONN once connected, with
     * EALREADY/EINPROGRESS while still connecting, and with the real error if
     * the connection failed.  (Same workaround RetroArch uses on 3DS.) */
    set_nonblock(g_sock);
    int rc = connect(g_sock, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0) {
        if (errno != EINPROGRESS && errno != EALREADY && errno != EWOULDBLOCK) {
            close(g_sock);
            g_sock = -1;
            return -3;
        }
        u64 start = osGetTime();
        for (;;) {
            struct pollfd pfd;
            pfd.fd = g_sock;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            poll(&pfd, 1, 20); /* short slices; result intentionally ignored */

            rc = connect(g_sock, (struct sockaddr *)&addr, sizeof(addr));
            if (rc == 0 || errno == EISCONN)
                break; /* connected */
            if (errno == EALREADY || errno == EINPROGRESS || errno == EWOULDBLOCK) {
                if (osGetTime() - start >= 4000) {
                    close(g_sock);
                    g_sock = -1;
                    return -4; /* timed out */
                }
                continue;
            }
            close(g_sock);
            g_sock = -1;
            return -5; /* refused / unreachable */
        }
    }
    g_rx_len = 0;
    return 0;
}

void net_disconnect(void) {
    if (g_sock >= 0) {
        close(g_sock);
        g_sock = -1;
    }
    g_rx_len = 0;
}

bool net_is_connected(void) {
    return g_sock >= 0;
}

/* send() all bytes on a non-blocking socket; waits briefly if the buffer is full */
static int send_all(const void *buf, uint32_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t left = len;
    u64 start = osGetTime();
    while (left) {
        ssize_t n = send(g_sock, p, left, 0);
        if (n > 0) {
            p += n;
            left -= (uint32_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (osGetTime() - start > 500)
                return -1;
            struct pollfd pfd;
            pfd.fd = g_sock;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            poll(&pfd, 1, 20);
            continue;
        }
        return -1;
    }
    return 0;
}

Result net_send_packet(uint16_t type, const void *payload, uint32_t length) {
    uint8_t hdr[A3DS_HEADER_SIZE];
    if (g_sock < 0)
        return -1;
    if (!a3ds_pack_header(hdr, type, 0, length))
        return -2;
    if (send_all(hdr, A3DS_HEADER_SIZE) < 0)
        return -3;
    if (length && payload) {
        if (send_all(payload, length) < 0)
            return -4;
    }
    return 0;
}

void net_log(const char *fmt, ...) {
    if (g_sock < 0)
        return;
    char buf[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    if (n >= (int)sizeof(buf))
        n = (int)sizeof(buf) - 1;
    net_send_packet(A3DS_PKT_LOG, buf, (uint32_t)n);
}

int net_poll_packet(uint16_t *type, uint8_t *payload, uint32_t cap, uint32_t *out_len) {
    if (g_sock < 0)
        return 0;

    uint8_t tmp[4096];
    ssize_t n = recv(g_sock, tmp, sizeof(tmp), 0);
    if (n > 0) {
        if (g_rx_len + (uint32_t)n > sizeof(g_rx))
            g_rx_len = 0; /* overflow reset */
        if (g_rx_len + (uint32_t)n <= sizeof(g_rx)) {
            memcpy(g_rx + g_rx_len, tmp, (size_t)n);
            g_rx_len += (uint32_t)n;
        }
    } else if (n == 0) {
        net_disconnect();
        return -1;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
        net_disconnect();
        return -1;
    }

    if (g_rx_len < A3DS_HEADER_SIZE)
        return 0;

    a3ds_header_t hdr;
    if (!a3ds_unpack_header(g_rx, &hdr)) {
        /* resync */
        memmove(g_rx, g_rx + 1, g_rx_len - 1);
        g_rx_len--;
        return 0;
    }
    uint32_t need = A3DS_HEADER_SIZE + hdr.length;
    if (g_rx_len < need)
        return 0;
    if (hdr.length > cap) {
        memmove(g_rx, g_rx + need, g_rx_len - need);
        g_rx_len -= need;
        return 0;
    }
    *type = hdr.type;
    *out_len = hdr.length;
    if (hdr.length)
        memcpy(payload, g_rx + A3DS_HEADER_SIZE, hdr.length);
    memmove(g_rx, g_rx + need, g_rx_len - need);
    g_rx_len -= need;
    return 1;
}
