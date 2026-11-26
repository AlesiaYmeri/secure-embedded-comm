/* test_uart.c - tests for the virtual UART driver.
 *  T1 loopback 256 B (exact equality, both directions)
 *  T2 read timeout when nothing is sent
 *  T3 peer closed -> UART_CLOSED
 *  T4 baud throttle: 256 B at 115200 baud must take >= ~22 ms
 *  T5 bad endpoint -> NULL */

#include "../drivers/uart_if.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
  #include <windows.h>
#endif

#define EP1   "127.0.0.1:50123"
#define EP2   "127.0.0.1:50124"
#define NB    256

static int g_fail = 0;
#define CHECK(c, msg) do { if (c) printf("  [PASS] %s\n", msg); \
    else { printf("  [FAIL] %s (line %d)\n", msg, __LINE__); g_fail++; } } while (0)

static double now_ms(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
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

/* Reads exactly n bytes (reads may be fragmented). */
static int read_exact(uart_dev_t *d, uint8_t *b, size_t n)
{
    size_t got = 0, k;
    while (got < n) {
        if (uart_read(d, b + got, n - got, &k, 2000) != UART_OK) return -1;
        got += k;
    }
    return 0;
}

/* T1-T3 server: echoes NB bytes, stays silent 400 ms, then closes. */
static void *echo_server(void *arg)
{
    uart_cfg_t cfg = { EP1, 1, 0 };
    uint8_t buf[NB];
    uart_dev_t *d = uart_open(&cfg);
    (void)arg;
    if (!d) return NULL;
    if (read_exact(d, buf, NB) == 0) uart_write(d, buf, NB);
    sleep_ms(400);
    uart_close(d);
    return NULL;
}

/* T4 server: throttled sender; measures how long writing NB bytes takes. */
static double g_write_ms = -1.0;

static void *throttled_server(void *arg)
{
    uart_cfg_t cfg = { EP2, 1, 115200 };
    uint8_t buf[NB];
    uart_dev_t *d = uart_open(&cfg);
    double t0;
    (void)arg;
    if (!d) return NULL;
    memset(buf, 0xA5, sizeof buf);
    t0 = now_ms();
    if (uart_write(d, buf, NB) == UART_OK) g_write_ms = now_ms() - t0;
    sleep_ms(200);              /* let the client drain before closing */
    uart_close(d);
    return NULL;
}

int main(void)
{
    pthread_t th;
    uart_cfg_t ccfg = { EP1, 0, 0 };
    uint8_t tx[NB], rx[NB];
    size_t k;
    int i;
    uart_dev_t *c;

    for (i = 0; i < NB; i++) tx[i] = (uint8_t)(i * 7 + 3);

    printf("T1: loopback %d bytes\n", NB);
    pthread_create(&th, NULL, echo_server, NULL);
    c = uart_open(&ccfg);
    CHECK(c != NULL, "client connected");
    if (!c) return 1;
    CHECK(uart_write(c, tx, NB) == UART_OK, "write 256 B");
    CHECK(read_exact(c, rx, NB) == 0 && memcmp(tx, rx, NB) == 0, "echo identical");

    printf("T2: timeout\n");
    CHECK(uart_read(c, rx, 1, &k, 100) == UART_TIMEOUT && k == 0,
          "UART_TIMEOUT after 100 ms");

    printf("T3: peer closed\n");
    CHECK(uart_read(c, rx, 1, &k, 2000) == UART_CLOSED,
          "UART_CLOSED after server closes");
    uart_close(c);
    pthread_join(th, NULL);

    printf("T4: baud throttle (115200 baud, 256 B => >= 22 ms)\n");
    {
        uart_cfg_t cc2 = { EP2, 0, 0 };
        pthread_t t2;
        uart_dev_t *cl;
        pthread_create(&t2, NULL, throttled_server, NULL);
        cl = uart_open(&cc2);
        CHECK(cl != NULL, "client connected");
        if (cl) {
            CHECK(read_exact(cl, rx, NB) == 0, "received 256 B");
            uart_close(cl);
        }
        pthread_join(t2, NULL);
        printf("  measured write time: %.2f ms (ideal 22.22 ms)\n", g_write_ms);
        CHECK(g_write_ms >= 21.0 && g_write_ms < 60.0, "write time within [21, 60) ms");
    }

    printf("T5: bad endpoint\n");
    {
        uart_cfg_t bad = { "not-an-endpoint", 0, 0 };
        CHECK(uart_open(&bad) == NULL, "NULL for bad endpoint");
    }

    printf("\n%s (%d failure(s))\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail ? 1 : 0;
}