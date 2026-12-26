/* NodeMCU PC — DOGSHOW slideshow (real ESP8266, 160 MHz).
 *
 * Loops 30 FLUX-generated dog pictures, stored in flash as 320x240 3bpp
 * (8px per 3 bytes), decoded into the frame buffer, and scanned out on the
 * 640x480 full-screen raster using the same pixel-/line-doubling engine as
 * ddfighter_fs.c.  Requires the board at 160 MHz (demo 80/160 MHz switch).
 *
 * Pixel bit0 -> GPIO13 (R), bit1 -> GPIO14 (G), bit2 -> GPIO15 (B); the 8
 * monitor colours are the R/G/B cube corners (see sim PALETTE). */

#include "dog_data.h"

/* ---------------- hardware ---------------- */
#define GPIO_OUT   (*(volatile unsigned*)0x60000300)
#define GPIO_W1TS  (*(volatile unsigned*)0x60000304)
#define GPIO_W1TC  (*(volatile unsigned*)0x60000308)
#define GPIO_EN    (*(volatile unsigned*)0x6000030C)

#define PIN_R 13
#define PIN_G 14
#define PIN_B 15
#define PIN_HS 5
#define PIN_VS 4
#define SYNC_HI  ((1u<<PIN_HS)|(1u<<PIN_VS))

#define SW 320
#define SH 240
#define OH 480                 /* full-screen: 480 active monitor lines (line x2) */

#define FRC1_LOAD  (*(volatile unsigned*)0x60000600)
#define FRC1_CTRL  (*(volatile unsigned*)0x60000608)
#define FRC1_INT   (*(volatile unsigned*)0x6000060C)
#define LINE_CYCLES 5120u      /* 32 us at 160 MHz */
#define LINES 525

static unsigned char vga_fb[SH][SW];
static volatile int vline;
static volatile unsigned fcount;   /* completed frames (for the slide timer) */

extern char _vectors[];

static inline unsigned rd_ccount(void){ unsigned c; __asm__ volatile("rsr.ccount %0":"=a"(c)); return c; }
static inline void wait_cycles(unsigned n){ unsigned t=rd_ccount(); while((unsigned)(rd_ccount()-t)<n); }

/* hold each output pixel ~2 monitor pixel-clocks so 320 px fill the 640-wide
 * active window (pixel doubling) */
#define PACE __asm__ volatile("nop;nop;nop;nop;nop;nop;nop;nop;nop")

void isr_body(void){
    FRC1_INT = 1;
    int l = vline;
    if(l==490) GPIO_W1TC=(1u<<PIN_VS);
    else if(l==492) GPIO_W1TS=(1u<<PIN_VS);
    GPIO_W1TC=(1u<<PIN_HS);
    wait_cycles(160);
    GPIO_W1TS=(1u<<PIN_HS);
    if(l<OH){
        const unsigned char *p=vga_fb[l>>1];
        int x=0;
        while(x<SW){
            unsigned a=p[x],b=p[x+1],c=p[x+2],d=p[x+3]; x+=4;
            GPIO_OUT=SYNC_HI|(a<<PIN_R); PACE;
            GPIO_OUT=SYNC_HI|(b<<PIN_R); PACE;
            GPIO_OUT=SYNC_HI|(c<<PIN_R); PACE;
            GPIO_OUT=SYNC_HI|(d<<PIN_R); PACE;
        }
        GPIO_OUT=SYNC_HI;
    }
    if(l==0) fcount++;
    vline = (l+1<LINES) ? l+1 : 0;
}

/* decode one packed 320x240 3bpp image into the framebuffer */
static void decode(int idx){
    const unsigned char *p = dog_data[idx];
    unsigned char *q = &vga_fb[0][0];
    int g, n = (SH * SW) >> 3;              /* groups of 8 px */
    for(g=0; g<n; g++){
        unsigned b0=p[0], b1=p[1], b2=p[2]; p+=3;
        q[0]= b0 & 7;
        q[1]=(b0 >> 3) & 7;
        q[2]=((b0 >> 6) & 3) | ((b1 & 1) << 2);
        q[3]=(b1 >> 1) & 7;
        q[4]=(b1 >> 4) & 7;
        q[5]=((b1 >> 7) & 1) | ((b2 & 3) << 1);
        q[6]=(b2 >> 2) & 7;
        q[7]=(b2 >> 5) & 7;
        q+=8;
    }
}

int main(void){
    int idx;
    GPIO_EN=(1u<<PIN_R)|(1u<<PIN_G)|(1u<<PIN_B)|(1u<<PIN_HS)|(1u<<PIN_VS);
    GPIO_OUT=SYNC_HI;

    __asm__ volatile("wsr.vecbase %0" : : "a"(_vectors));
    __asm__ volatile("wsr.ps %0" : : "a"(0));
    FRC1_LOAD=LINE_CYCLES;
    FRC1_CTRL=0x40u|0x80u;                  /* div=1, auto-reload, enable */
    vline=0; fcount=0;
    __asm__ volatile("wsr.intenable %0" : : "a"(1u));

    idx=0;
    for(;;){
        unsigned t;
        decode(idx);
        t = fcount + 110;                   /* ~1.85 s per slide @59.5 Hz */
        while(fcount < t){ }
        idx++; if(idx>=NDOG) idx=0;
    }
    return 0;
}
