/* Shared VGA output module — see vga.h. */
#include "vga.h"

#define GPO   (*(volatile unsigned *)0x60000300u)  /* output (write = 1 pixel) */
#define GPOS  (*(volatile unsigned *)0x60000304u)  /* W1TS: set */
#define GPOC  (*(volatile unsigned *)0x60000308u)  /* W1TC: clear */
#define GPEN  (*(volatile unsigned *)0x6000030Cu)  /* enable */

#define PIN_H (1u << 5)
#define PIN_V (1u << 4)
#define BASE  (PIN_H | PIN_V)

#define LINE_CYCLES 2560u        /* 32us @80MHz -> 31.25kHz line */
#define LINES 525u

unsigned char vga_fb[VGA_MAXH][VGA_MAXW];
int vga_width = 256, vga_height = 192;
void (*vga_hook)(int line) = 0;

static inline unsigned ccount(void) {
    unsigned c;
    __asm__ volatile("rsr.ccount %0" : "=a"(c));
    return c;
}
static inline void dcycle(unsigned n) {
    unsigned t = ccount();
    while ((unsigned)(ccount() - t) < n) ;
}

void vga_present(void) {
    static int inited = 0;
    if (!inited) {
        inited = 1;
        GPEN = (1u << 4) | (1u << 5) | (1u << 13) | (1u << 14) | (1u << 15);
        GPOS = BASE;
    }
    int active = vga_height * 2;                 /* each row shown on two scanlines */
    for (unsigned line = 0; line < LINES; line++) {
        unsigned t0 = ccount();
        if (line == 490) GPOC = PIN_V;           /* VSYNC negative pulse */
        else if (line == 492) GPOS = PIN_V;
        GPOC = PIN_H;                            /* HSYNC negative pulse ~2us */
        dcycle(160);
        GPOS = PIN_H;
        if ((int)line < active) {
            dcycle(160);                         /* align pixels with espvgax2 */
            const unsigned char *p = vga_fb[line >> 1];
            int x = 0;
            while (x < vga_width) {              /* unrolled pixel push ~5 cyc/px */
                unsigned a = p[x], b = p[x + 1], c = p[x + 2], d = p[x + 3];
                x += 4;
                GPO = BASE | (a << 13);
                GPO = BASE | (b << 13);
                GPO = BASE | (c << 13);
                GPO = BASE | (d << 13);
            }
            GPO = BASE;
        }
        if (vga_hook) vga_hook((int)line);       /* firmware work in the slack */
        while ((unsigned)(ccount() - t0) < LINE_CYCLES) ;
    }
}
