#ifndef UART_IF_H
#define UART_IF_H

#include <stddef.h>
#include <stdint.h>

/* Abstract UART interface.
 * Implementations: uart_virtual.c (TCP loopback on laptop), uart_hw.c (MCU, Phase 2).
 * Everything above drivers/ must use only this API. */

typedef struct uart_dev uart_dev_t;   /* opaque, defined per implementation */

typedef enum {
    UART_OK       =  0,
    UART_ERR      = -1,
    UART_TIMEOUT  = -2,
    UART_CLOSED   = -3
} uart_status_t;

typedef struct {
    const char *endpoint;   /* virtual: "127.0.0.1:5000"; hw: "UART1" */
    int         is_server;  /* virtual only: 1 = listen/accept, 0 = connect */
    uint32_t    baud;       /* hw: real baud; virtual: throttles TX (0 = off) */
} uart_cfg_t;

/* Returns NULL on failure. Virtual server blocks until a peer connects;
 * virtual client retries for ~5 s so start order does not matter. */
uart_dev_t   *uart_open(const uart_cfg_t *cfg);
void          uart_close(uart_dev_t *dev);

/* Writes exactly len bytes or returns an error. */
uart_status_t uart_write(uart_dev_t *dev, const uint8_t *buf, size_t len);

/* Reads up to len bytes into buf; *out_read = bytes received.
 * Returns UART_TIMEOUT if nothing arrived within timeout_ms,
 * UART_CLOSED if the peer closed the line. */
uart_status_t uart_read(uart_dev_t *dev, uint8_t *buf, size_t len,
                        size_t *out_read, uint32_t timeout_ms);

#endif /* UART_IF_H */