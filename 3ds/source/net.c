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
/* Receive ring: big enough for header + the largest packet we accept (256 KB,
 * same as g_payload in main.c) so a large IDR can never trigger an overflow wipe. */
#define RX_MAX_PAYLOAD (256 * 1024)
#define RX_CHUNK       16384
#define RX_PUMP_LOOPS  64
static uint8_t g_rx[A3DS_HEADER_SIZE + RX_MAX_PAYLOAD];
static uint32_t g_rx_off = 0; /* start of unread data */
static uint32_t g_rx_len = 0; /* end of valid data */
static uint32_t g_rx_skip = 0; /* bytes of an oversized packet still to discard */
static bool g_rx_eof = false;
static int g_rcvbuf_rc = 0, g_rcvbuf_val = 0;

/*
 * v0.1.9: dedicated TCP receive thread.
 *
 * The 3DS soc kernel receive window is only ~8 KB (SO_RCVBUF can't be raised:
 * getsockopt returns -1). Draining recv() once per 16.6 ms vblank let that
 * window fill while mvd:STD decoded/rendered, so the NUC sender was
 * rwnd-limited ~74% of the time with a standing 50-71 KB queue (~150-200 ms
 * lag) that came out in stutter-and-jump bursts. This thread is the ONLY
 * caller of recv(): it polls the non-blocking socket every millisecond and
 * moves bytes into a single-producer/single-consumer byte ring, keeping the
 * kernel window nearly empty no matter what the main thread is doing. The
 * main thread (net_pump) moves ring bytes into g_rx and parses packets.
 * Ring indices are free-running byte counters guarded by a LightLock; data is
 * copied outside the lock (SPSC: producer only writes free space, consumer
 * only reads filled space).
 */
#define RING_SIZE      (512 * 1024) /* power of two */
#define RING_RECV_MAX  16384
static uint8_t g_ring[RING_SIZE];
static u32 g_ring_w = 0; /* total bytes written (producer) */
static u32 g_ring_r = 0; /* total bytes read (consumer)    */
static LightLock g_ring_lock;
static bool g_ring_lock_init = false;
static Thread g_rx_thread = NULL;
static volatile bool g_rx_run = false;
static volatile bool g_rx_thread_eof = false; /* socket closed / hard error (set by thread) */
static volatile u32 g_rx_peak = 0;            /* max ring fill seen (bytes), for the stats log */
static volatile u32 g_rx_full_waits = 0;      /* times the ring was full (main thread behind) */

static void ring_counts(u32 *w, u32 *r) {
    LightLock_Lock(&g_ring_lock);
    *w = g_ring_w;
    *r = g_ring_r;
    LightLock_Unlock(&g_ring_lock);
}

static void rx_thread_main(void *arg) {
    (void)arg;
    const int sock = g_sock; /* fixed for this thread's lifetime; closed only after join */
    while (g_rx_run) {
        u32 w, r;
        ring_counts(&w, &r);
        u32 used = w - r;
        if (used > g_rx_peak)
            g_rx_peak = used;
        u32 space = RING_SIZE - used;
        if (space == 0) {
            g_rx_full_waits++;
            svcSleepThread(1000000LL); /* main thread is behind; let it catch up */
            continue;
        }
        u32 pos = w & (RING_SIZE - 1);
        u32 want = RING_SIZE - pos; /* contiguous */
        if (want > space)
            want = space;
        if (want > RING_RECV_MAX)
            want = RING_RECV_MAX;
        ssize_t n = recv(sock, g_ring + pos, want, 0);
        if (n > 0) {
            LightLock_Lock(&g_ring_lock);
            g_ring_w = w + (u32)n;
            LightLock_Unlock(&g_ring_lock);
            continue; /* keep draining while data is there */
        }
        if (n == 0) {
            g_rx_thread_eof = true;
            break;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            svcSleepThread(1000000LL); /* 1 ms: 8 KB window fills in ~50 ms at 1.3 Mbps */
            continue;
        }
        g_rx_thread_eof = true; /* hard error */
        break;
    }
}

static void rx_thread_stop(void) {
    if (!g_rx_thread)
        return;
    g_rx_run = false;
    threadJoin(g_rx_thread, U64_MAX);
    threadFree(g_rx_thread);
    g_rx_thread = NULL;
}

static bool rx_thread_start(void) {
    if (!g_ring_lock_init) {
        LightLock_Init(&g_ring_lock);
        g_ring_lock_init = true;
    }
    g_ring_w = g_ring_r = 0;
    g_rx_peak = 0;
    g_rx_full_waits = 0;
    g_rx_thread_eof = false;
    g_rx_run = true;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    s32 p = prio > 0x19 ? prio - 1 : prio; /* slightly above the main/UI thread */
    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
    if (n3ds)
        g_rx_thread = threadCreate(rx_thread_main, NULL, 16 * 1024, p, 2, false); /* New 3DS core 2 */
    if (!g_rx_thread)
        g_rx_thread = threadCreate(rx_thread_main, NULL, 16 * 1024, p, -2, false); /* app core */
    if (!g_rx_thread) {
        g_rx_run = false;
        return false;
    }
    return true;
}

void net_rx_info(u32 *peak, u32 *full_waits, int *core2) {
    if (peak) *peak = g_rx_peak;
    if (full_waits) *full_waits = g_rx_full_waits;
    if (core2) {
        bool n3ds = false;
        APT_CheckNew3DS(&n3ds);
        *core2 = n3ds ? 1 : 0;
    }
}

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
    g_rx_off = g_rx_len = g_rx_skip = 0;
    g_rx_eof = false;

    /* Bigger kernel receive buffer so Wi-Fi bursts / keyframes queue up in soc
     * instead of stalling the sender (soc buffer itself is 1 MB, see net_init). */
    int want = 65536;
    g_rcvbuf_rc = setsockopt(g_sock, SOL_SOCKET, SO_RCVBUF, &want, sizeof(want));
    socklen_t sl = sizeof(g_rcvbuf_val);
    g_rcvbuf_val = 0;
    if (getsockopt(g_sock, SOL_SOCKET, SO_RCVBUF, &g_rcvbuf_val, &sl) != 0)
        g_rcvbuf_val = -1;
    if (!rx_thread_start()) {
        close(g_sock);
        g_sock = -1;
        return -6; /* could not start the receive thread */
    }
    return 0;
}

void net_rcvbuf_info(int *set_rc, int *value) {
    if (set_rc) *set_rc = g_rcvbuf_rc;
    if (value) *value = g_rcvbuf_val;
}

void net_disconnect(void) {
    rx_thread_stop(); /* join before close: the thread never sees a stale fd */
    if (g_sock >= 0) {
        close(g_sock);
        g_sock = -1;
    }
    g_rx_off = g_rx_len = g_rx_skip = 0;
    g_rx_eof = false;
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

/* Move everything the receive thread has buffered into g_rx (the parse
 * buffer). Never touches the socket: only rx_thread_main calls recv(). */
int net_pump(void) {
    if (g_sock < 0)
        return -1;
    if (g_rx_off == g_rx_len)
        g_rx_off = g_rx_len = 0;
    for (int loops = 0; loops < RX_PUMP_LOOPS; loops++) {
        u32 w, r;
        ring_counts(&w, &r);
        u32 avail = w - r;
        if (avail == 0) {
            if (g_rx_thread_eof)
                g_rx_eof = true;
            break;
        }
        if (g_rx_off > 0 && sizeof(g_rx) - g_rx_len < RX_CHUNK) {
            memmove(g_rx, g_rx + g_rx_off, g_rx_len - g_rx_off); /* compact */
            g_rx_len -= g_rx_off;
            g_rx_off = 0;
        }
        uint32_t space = (uint32_t)sizeof(g_rx) - g_rx_len;
        if (space == 0)
            break; /* full: caller must consume packets first */
        u32 pos = r & (RING_SIZE - 1);
        u32 n = RING_SIZE - pos;
        if (n > avail) n = avail;
        if (n > space) n = space;
        memcpy(g_rx + g_rx_len, g_ring + pos, n);
        LightLock_Lock(&g_ring_lock);
        g_ring_r = r + n;
        LightLock_Unlock(&g_ring_lock);
        g_rx_len += n;
        if (g_rx_skip) {
            uint32_t d = g_rx_len - g_rx_off;
            if (d > g_rx_skip)
                d = g_rx_skip;
            g_rx_off += d;
            g_rx_skip -= d;
        }
    }
    return 0;
}

/* Parses one buffered packet; only touches the socket when no full packet is
 * buffered. Returns 1 packet, 0 none yet, -1 disconnected (after buffered data
 * has been consumed). */
int net_poll_packet(uint16_t *type, uint8_t *payload, uint32_t cap, uint32_t *out_len) {
    if (g_sock < 0)
        return 0;

    for (int attempt = 0; attempt < 2; attempt++) {
        while (g_rx_len - g_rx_off >= A3DS_HEADER_SIZE) {
            a3ds_header_t hdr;
            if (!a3ds_unpack_header(g_rx + g_rx_off, &hdr)) {
                g_rx_off++; /* resync one byte at a time */
                continue;
            }
            uint32_t need = A3DS_HEADER_SIZE + hdr.length;
            if (hdr.length > cap || hdr.length > RX_MAX_PAYLOAD) {
                /* too big to ever buffer: discard it as it streams in */
                uint32_t have = g_rx_len - g_rx_off;
                if (have >= need) {
                    g_rx_off += need;
                } else {
                    g_rx_off = g_rx_len;
                    g_rx_skip = need - have;
                }
                continue;
            }
            if (g_rx_len - g_rx_off < need)
                break; /* incomplete: need more bytes */
            *type = hdr.type;
            *out_len = hdr.length;
            if (hdr.length)
                memcpy(payload, g_rx + g_rx_off + A3DS_HEADER_SIZE, hdr.length);
            g_rx_off += need;
            return 1;
        }
        if (attempt == 0) {
            if (g_rx_eof)
                break;
            net_pump();
        }
    }
    if (g_rx_eof) {
        net_disconnect();
        return -1;
    }
    return 0;
}
