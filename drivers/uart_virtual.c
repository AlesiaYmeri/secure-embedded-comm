/* uart_virtual.c - virtual UART over TCP loopback (Phase 1, laptop only).
 *
 * MODEL, NOT HARDWARE: TCP replaces the wire. When cfg->baud > 0 the
 * transmitter is paced at baud/10 bytes/s (8N1 = 10 bits per byte) so that
 * timing resembles a serial link such as HC-05. This is a simulation of
 * serial timing only; it says nothing about real radio latency or errors.
 *
 * Builds on Windows (Winsock2, MSYS2 UCRT64) and POSIX (Linux/macOS). */

#include "uart_if.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  typedef SOCKET sock_t;
  #define SOCK_INVALID INVALID_SOCKET
  #define sock_close closesocket
  static int g_wsa_refs = 0;
#else
  #include <arpa/inet.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <sys/select.h>
  #include <sys/socket.h>
  #include <time.h>
  #include <unistd.h>
  typedef int sock_t;
  #define SOCK_INVALID (-1)
  #define sock_close close
#endif

struct uart_dev {
    sock_t   s;
    uint32_t baud;
    uint64_t tx_free_us;   /* time when the virtual TX line becomes idle */
};

/* ---------- time helpers ---------- */

static uint64_t now_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)((c.QuadPart * 1000000ULL) / (uint64_t)f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
#endif
}

static void sleep_ms(unsigned ms)
{
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

/* Wait until 'deadline' (us). Sleeps for the coarse part, spins for the
 * rest: Windows Sleep() has ~1-15 ms granularity, too coarse for 115200 baud. */
static void wait_until_us(uint64_t deadline)
{
    for (;;) {
        uint64_t t = now_us();
        if (t >= deadline) return;
        if (deadline - t > 3000) sleep_ms((unsigned)((deadline - t - 2000) / 1000));
    }
}

/* ---------- socket helpers ---------- */

static int net_init(void)
{
#ifdef _WIN32
    if (g_wsa_refs == 0) {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return -1;
    }
    g_wsa_refs++;
#endif
    return 0;
}

static void net_deinit(void)
{
#ifdef _WIN32
    if (g_wsa_refs > 0 && --g_wsa_refs == 0) WSACleanup();
#endif
}

/* Parses "host:port" into a sockaddr_in. Returns 0 on success. */
static int parse_endpoint(const char *ep, struct sockaddr_in *out)
{
    char host[64];
    const char *colon;
    size_t hl;
    long port;

    if (!ep || !(colon = strrchr(ep, ':'))) return -1;
    hl = (size_t)(colon - ep);
    if (hl == 0 || hl >= sizeof host) return -1;
    memcpy(host, ep, hl);
    host[hl] = '\0';

    port = strtol(colon + 1, NULL, 10);
    if (port <= 0 || port > 65535) return -1;

    memset(out, 0, sizeof *out);
    out->sin_family = AF_INET;
    out->sin_port   = htons((unsigned short)port);
    return inet_pton(AF_INET, host, &out->sin_addr) == 1 ? 0 : -1;
}

static sock_t open_server(const struct sockaddr_in *addr)
{
    sock_t ls, cs;
    int one = 1;

    ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls == SOCK_INVALID) return SOCK_INVALID;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);

    if (bind(ls, (const struct sockaddr *)addr, sizeof *addr) != 0 ||
        listen(ls, 1) != 0) {
        sock_close(ls);
        return SOCK_INVALID;
    }
    cs = accept(ls, NULL, NULL);
    sock_close(ls);               /* point-to-point: one peer only */
    return cs;
}

static sock_t open_client(const struct sockaddr_in *addr)
{
    int attempt;
    for (attempt = 0; attempt < 50; attempt++) {   /* ~5 s total */
        sock_t s = socket(AF_INET, SOCK_STREAM, 0);
        if (s == SOCK_INVALID) return SOCK_INVALID;
        if (connect(s, (const struct sockaddr *)addr, sizeof *addr) == 0) return s;
        sock_close(s);
        sleep_ms(100);
    }
    return SOCK_INVALID;
}

/* ---------- public API ---------- */

uart_dev_t *uart_open(const uart_cfg_t *cfg)
{
    struct sockaddr_in addr;
    uart_dev_t *dev;
    sock_t s;
    int one = 1;

    if (!cfg || parse_endpoint(cfg->endpoint, &addr) != 0) return NULL;
    if (net_init() != 0) return NULL;

    s = cfg->is_server ? open_server(&addr) : open_client(&addr);
    if (s == SOCK_INVALID) { net_deinit(); return NULL; }

    /* Disable Nagle: a UART sends bytes immediately, it does not batch. */
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);

    dev = (uart_dev_t *)calloc(1, sizeof *dev);
    if (!dev) { sock_close(s); net_deinit(); return NULL; }
    dev->s    = s;
    dev->baud = cfg->baud;
    return dev;
}

void uart_close(uart_dev_t *dev)
{
    if (!dev) return;
    sock_close(dev->s);
    free(dev);
    net_deinit();
}

uart_status_t uart_write(uart_dev_t *dev, const uint8_t *buf, size_t len)
{
    size_t sent = 0;

    if (!dev || (!buf && len)) return UART_ERR;

    /* Baud throttle: the line is busy until the previous write finished. */
    if (dev->baud > 0 && len > 0) {
        uint64_t t = now_us();
        uint64_t start = dev->tx_free_us > t ? dev->tx_free_us : t;
        uint64_t dur = ((uint64_t)len * 10ULL * 1000000ULL) / dev->baud;
        wait_until_us(start);
        dev->tx_free_us = start + dur;
    }

    while (sent < len) {
        int n = send(dev->s, (const char *)buf + sent, (int)(len - sent), 0);
        if (n <= 0) return UART_ERR;
        sent += (size_t)n;
    }

    /* Hold the caller until the bytes would have left the wire. */
    if (dev->baud > 0) wait_until_us(dev->tx_free_us);
    return UART_OK;
}

uart_status_t uart_read(uart_dev_t *dev, uint8_t *buf, size_t len,
                        size_t *out_read, uint32_t timeout_ms)
{
    fd_set rfds;
    struct timeval tv;
    int r, n;

    if (out_read) *out_read = 0;
    if (!dev || !buf || len == 0) return UART_ERR;

    FD_ZERO(&rfds);
    FD_SET(dev->s, &rfds);
    tv.tv_sec  = (long)(timeout_ms / 1000);
    tv.tv_usec = (long)(timeout_ms % 1000) * 1000;

    r = select((int)dev->s + 1, &rfds, NULL, NULL, &tv);
    if (r == 0) return UART_TIMEOUT;
    if (r < 0)  return UART_ERR;

    n = recv(dev->s, (char *)buf, (int)len, 0);
    if (n == 0) return UART_CLOSED;
    if (n < 0)  return UART_ERR;
    if (out_read) *out_read = (size_t)n;
    return UART_OK;
}