/* Strict UART model + terminal bridge — see uartmon.h. */
#include "uartmon.h"

#define APB_HZ     80000000u          /* UART/APB reference clock (fixed)   */
#define OVERSAMPLE 16                 /* RX sampling rate (x baud)          */
#define QRING      4096               /* ring buffer size (power of two-ish) */

typedef struct {
    uint8_t  q[QRING];
    int      head, tail;              /* head = write, tail = read */
    int      active, bit;
    uint8_t  sh;
    uint32_t acc;
    int      line;
    uint32_t done;
} TxEng;

typedef struct {
    int      state;                   /* 0 idle, 1 start, 2 data, 3 stop */
    uint32_t scnt, acc;
    int      dbit, prev;
    uint8_t  sh;
    uint8_t  q[QRING];
    int      head, tail;
    uint32_t done;
} RxEng;

static int      enabled = 1;
static uint32_t cpu_hz  = 80000000u;
static uint32_t clkdiv  = 0;
static uint32_t baud    = 115200u;

static TxEng esp_tx, term_tx;
static RxEng term_rx, esp_rx;         /* term_rx <- esp_tx.line ; esp_rx <- term_tx.line */

static int q_push(uint8_t *q, int *head, int *tail, uint8_t v) {
    int nh = *head + 1; if (nh >= QRING) nh = 0;
    if (nh == *tail) return 0;        /* full: drop */
    q[*head] = v; *head = nh; return 1;
}
static int q_pop(uint8_t *q, int *head, int *tail, int *v) {
    if (*head == *tail) return 0;
    *v = q[*tail]; int nt = *tail + 1; if (nt >= QRING) nt = 0; *tail = nt; return 1;
}

static void recompute_baud(void) {
    uint32_t d = clkdiv & 0xFFFFFu;   /* UART_CLKDIV integer part */
    baud = d ? (APB_HZ / d) : 115200u;
    if (baud == 0) baud = 115200u;
}

void uartmon_reset(void) {
    esp_tx.head = esp_tx.tail = esp_tx.active = esp_tx.bit = 0; esp_tx.acc = 0; esp_tx.line = 1; esp_tx.done = 0;
    term_tx.head = term_tx.tail = term_tx.active = term_tx.bit = 0; term_tx.acc = 0; term_tx.line = 1; term_tx.done = 0;
    term_rx.state = term_rx.scnt = term_rx.acc = term_rx.dbit = 0; term_rx.prev = 1; term_rx.sh = 0; term_rx.head = term_rx.tail = 0; term_rx.done = 0;
    esp_rx.state = esp_rx.scnt = esp_rx.acc = esp_rx.dbit = 0; esp_rx.prev = 1; esp_rx.sh = 0; esp_rx.head = esp_rx.tail = 0; esp_rx.done = 0;
    clkdiv = 0; recompute_baud();
}
void uartmon_set_cpu_hz(uint32_t hz) { if (hz) cpu_hz = hz; }
void uartmon_set_enabled(int on) { enabled = on ? 1 : 0; }
int  uartmon_enabled(void) { return enabled; }

/* ---- one bit time of a transmitter ---- */
static void tx_bit(TxEng *t) {
    if (!t->active) {
        int v;
        if (!q_pop(t->q, &t->head, &t->tail, &v)) { t->line = 1; return; }
        t->sh = (uint8_t)v; t->active = 1; t->bit = 0; t->line = 0;   /* start bit */
        return;
    }
    t->bit++;
    if (t->bit <= 8) t->line = (t->sh >> (t->bit - 1)) & 1;           /* data LSB first */
    else if (t->bit == 9) t->line = 1;                                /* stop bit */
    else { t->active = 0; t->line = 1; t->done++; }
}
static void tx_cycle(TxEng *t) {
    t->acc += baud;
    if (t->acc < cpu_hz) return;
    t->acc -= cpu_hz;
    tx_bit(t);
}

/* ---- one oversample tick of a receiver ---- */
static void rx_tick(RxEng *r, int line) {
    if (r->state == 0) {
        if (r->prev == 1 && line == 0) { r->state = 1; r->scnt = 0; }
    } else if (r->state == 1) {                       /* mid of start bit */
        r->scnt++;
        if (r->scnt >= OVERSAMPLE / 2) {
            if (line == 0) { r->state = 2; r->scnt = 0; r->dbit = 0; r->sh = 0; }
            else r->state = 0;
        }
    } else if (r->state == 2) {                        /* 8 data bits */
        r->scnt++;
        if (r->scnt >= OVERSAMPLE) {
            r->scnt = 0;
            if (line) r->sh |= (uint8_t)(1u << r->dbit);
            if (++r->dbit == 8) r->state = 3;
        }
    } else {                                           /* stop bit */
        r->scnt++;
        if (r->scnt >= OVERSAMPLE) {
            r->scnt = 0;
            if (line == 1) { q_push(r->q, &r->head, &r->tail, r->sh); r->done++; }
            r->state = 0;
        }
    }
    r->prev = line;
}
static void rx_cycle(RxEng *r, int line) {
    r->acc += baud * OVERSAMPLE;
    if (r->acc < cpu_hz) { r->prev = line; return; }
    r->acc -= cpu_hz;
    rx_tick(r, line);
}

void uartmon_advance(void) {
    if (!enabled) return;
    tx_cycle(&esp_tx);
    rx_cycle(&term_rx, esp_tx.line);
    tx_cycle(&term_tx);
    rx_cycle(&esp_rx, term_tx.line);
}

/* ---- ESP register interface ---- */
void uartmon_fifo_write(uint32_t v) {
    uint8_t b = (uint8_t)v;
    if (!enabled) { q_push(term_rx.q, &term_rx.head, &term_rx.tail, b); esp_tx.done++; return; }
    q_push(esp_tx.q, &esp_tx.head, &esp_tx.tail, b);
}
uint32_t uartmon_fifo_read(void) {
    int v = 0;
    if (q_pop(esp_rx.q, &esp_rx.head, &esp_rx.tail, &v)) return (uint32_t)(v & 0xFF);
    return 0;
}
void uartmon_set_clkdiv(uint32_t v) { clkdiv = v; recompute_baud(); }
uint32_t uartmon_status(void) {
    uint32_t rxc = (uint32_t)((esp_rx.head - esp_rx.tail + QRING) % QRING);
    uint32_t txc = (uint32_t)((esp_tx.head - esp_tx.tail + QRING) % QRING) + (esp_tx.active ? 1u : 0u);
    return (rxc & 0xFFu) | ((txc & 0xFFu) << 16);
}

/* ---- terminal bridge ---- */
uint32_t uartmon_baud(void) { return baud; }
int  uartmon_take_tx(void) {
    int v = 0;
    if (q_pop(term_rx.q, &term_rx.head, &term_rx.tail, &v)) return v & 0xFF;
    return -1;
}
void uartmon_send_rx(int c) {
    uint8_t b = (uint8_t)c;
    if (!enabled) { q_push(esp_rx.q, &esp_rx.head, &esp_rx.tail, b); esp_rx.done++; return; }
    q_push(term_tx.q, &term_tx.head, &term_tx.tail, b);
}
int uartmon_tx_line(void) { return esp_tx.line; }
int uartmon_rx_line(void) { return term_tx.line; }
uint32_t uartmon_tx_count(void) { return esp_tx.done; }
uint32_t uartmon_rx_count(void) { return esp_rx.done; }
