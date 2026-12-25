/* VGA test-pattern firmware (bare-metal ESP8266).
 *
 * Output layer timing follows espvgax2 (smaffer): negative sync, one HSYNC
 * pulse per scanline at ~31.25kHz (32us line = 2560 CPU cycles @80MHz), 525
 * lines/frame -> ~59.5Hz VSYNC, VSYNC negative pulse on lines 490..492.
 *
 * Pin mapping matches this project's hardware design:
 *   GPIO13/14/15 = R/G/B (3-bit DAC, 8 colors), HSYNC = GPIO5, VSYNC = GPIO4.
 *
 * Unlike the scanline-render firmware, the picture here comes from a real
 * framebuffer that is pushed out with a cycle-exact line generator (the same
 * structure espvgax2 uses in its TIMER1 ISR).  Game logic would run in the
 * horizontal/vertical blanking windows. */
#include <stdint.h>
typedef uint32_t u32;
typedef uint8_t  u8;

#define GPO  (*(volatile u32 *)0x60000300u)   /* GPIO output (write = one pixel) */
#define GPOS (*(volatile u32 *)0x60000304u)   /* W1TS: set bits                   */
#define GPOC (*(volatile u32 *)0x60000308u)   /* W1TC: clear bits                 */
#define GPEN (*(volatile u32 *)0x6000030Cu)   /* GPIO enable                      */

#define PIN_H (1u << 5)                        /* HSYNC GPIO5 */
#define PIN_V (1u << 4)                        /* VSYNC GPIO4 */
#define COL0  (1u << 13)

#define W 256
#define H 192
#define LINE_CYCLES 2560u                      /* 32us @80MHz => 31.25kHz line */
#define LINES 525u

static u8 fb[H][W];                            /* 4bpp used as 1 byte/pixel (8 col) */

static inline u32 ccount(void) {
    u32 c;
    __asm__ volatile("rsr.ccount %0" : "=a"(c));
    return c;
}
static inline void delay_cycles(u32 n) {
    u32 t = ccount();
    while ((u32)(ccount() - t) < n) ;
}

static void build_pattern(void) {
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            u8 c = (u8)((x / 32) & 7);                        /* 8 vertical colour bars */
            if (x < 1 || x >= W - 1 || y < 1 || y >= H - 1) c = 7; /* white border */
            fb[y][x] = c;
        }
    }
}

int main(void) {
    build_pattern();
    GPEN = PIN_V | PIN_H | COL0 | (COL0 << 1) | (COL0 << 2);  /* 4,5,13,14,15 outputs */
    GPOS = PIN_V | PIN_H;                                     /* sync idle high */
    for (;;) {
        for (u32 line = 0; line < LINES; line++) {
            u32 t0 = ccount();
            /* VSYNC negative pulse on lines 490..492 (espvgax2 timing) */
            if (line == 490) GPOC = PIN_V;
            else if (line == 492) GPOS = PIN_V;
            /* HSYNC negative pulse ~2us */
            GPOC = PIN_H;
            delay_cycles(160);
            GPOS = PIN_H;
            /* active video: 192 rows, each shown on two scanlines */
            if (line < (u32)(H * 2)) {
                delay_cycles(160);
                const u8 *p = fb[line >> 1];
                u32 base = PIN_H | PIN_V;                    /* sync high during active */
                for (int x = 0; x < W; x += 4) {             /* unrolled: ~5 cyc/pixel */
                    u32 a = p[0], b = p[1], c = p[2], d = p[3];
                    p += 4;
                    GPO = base | (a << 13);
                    GPO = base | (b << 13);
                    GPO = base | (c << 13);
                    GPO = base | (d << 13);
                }
                GPO = base;                                  /* blank pixels, keep sync */
            }
            while ((u32)(ccount() - t0) < LINE_CYCLES) ;       /* pad to exact line */
        }
    }
    return 0;
}
