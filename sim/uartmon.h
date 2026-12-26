/* Strict UART model + terminal bridge — see uartmon.c.
 *
 * Models the ESP8266 UART at the SIGNAL level: bytes written to UART_FIFO are
 * shifted out bit-by-bit (start/8 data/stop) on the TX line at the baud rate
 * derived from UART_CLKDIV (baud = 80 MHz APB / clkdiv); the RX line is sampled
 * the same way.  A "terminal" attached to the same wire frames/deframes the
 * serial line at 16x oversampling, so what you see is what a real serial
 * console would decode.  Independent of the CPU clock (APB stays 80 MHz). */
#ifndef UARTMON_H
#define UARTMON_H

#include <stdint.h>

void uartmon_reset(void);
void uartmon_set_cpu_hz(uint32_t hz);
void uartmon_set_enabled(int on);
int  uartmon_enabled(void);
void uartmon_advance(void);                 /* call once per CPU cycle */

/* ESP8266 UART register interface (offsets from 0x60000000) */
void     uartmon_fifo_write(uint32_t v);    /* 0x00 write -> queue TX byte      */
uint32_t uartmon_fifo_read(void);           /* 0x00 read  -> next RX byte       */
void     uartmon_set_clkdiv(uint32_t v);    /* 0x14 */
uint32_t uartmon_status(void);              /* 0x1C  rxfifo_cnt | txfifo<<16    */

/* Terminal bridge */
uint32_t uartmon_baud(void);
int  uartmon_take_tx(void);                 /* next byte the ESP TX'd, or -1    */
void uartmon_send_rx(int c);                /* terminal -> ESP (queue a byte)   */
int  uartmon_tx_line(void);                 /* ESP TX pin level (1 = idle)      */
int  uartmon_rx_line(void);                 /* ESP RX pin level (1 = idle)      */
uint32_t uartmon_tx_count(void);            /* bytes sent by the ESP            */
uint32_t uartmon_rx_count(void);            /* bytes received by the ESP        */

#endif
