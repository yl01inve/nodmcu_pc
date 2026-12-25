/* NodeMCU PC — video/keyboard bring-up firmware (bare-metal, no SDK).
   Drives VGA via the 3-bit DAC on GPIO13/14/15 and HSYNC/VSYNC on GPIO5/4,
   exactly as in the hardware design.  Runs on the emulated ESP8266 CPU. */

#define GPIO_OUT   (*(volatile unsigned*)0x60000300)
#define GPIO_W1TS  (*(volatile unsigned*)0x60000304)
#define GPIO_W1TC  (*(volatile unsigned*)0x60000308)
#define GPIO_EN    (*(volatile unsigned*)0x6000030C)
#define GPIO_IN    (*(volatile unsigned*)0x60000318)

#define PIN_R 13
#define PIN_G 14
#define PIN_B 15
#define PIN_HS 5
#define PIN_VS 4
#define SYNC_HI  ((1u<<PIN_HS)|(1u<<PIN_VS))

static unsigned char colbuf[320];          /* per-column bar colour (.bss, DRAM) */

static void small_delay(void){ for (volatile int i=0;i<6;i++) __asm__ volatile("nop"); }

int main(void){
    int x, y;
    GPIO_EN = (1u<<PIN_R)|(1u<<PIN_G)|(1u<<PIN_B)|(1u<<PIN_HS)|(1u<<PIN_VS);
    GPIO_OUT = SYNC_HI;

    for (x = 0; x < 320; x++) {
        unsigned b = (unsigned)(x >> 5);        /* 32-px bars, no division */
        if (x < 8 || x >= 312) b = 0;           /* black border */
        colbuf[x] = (unsigned char)(b & 7);
    }

    unsigned frame = 0;
    for(;;){
        GPIO_W1TC = (1u<<PIN_VS);               /* VSYNC low -> frame start */
        small_delay();
        GPIO_W1TS = (1u<<PIN_VS);

        for(y=0;y<240;y++){
            unsigned blk = (y>=100 && y<108);   /* draw block only on these rows */
            GPIO_W1TC = (1u<<PIN_HS);           /* HSYNC low -> new line */
            small_delay();
            GPIO_W1TS = (1u<<PIN_HS);
            for(x=0;x<320;x++){
                unsigned c = colbuf[x];
                if (y < 8 || y >= 232) c = 0;
                if (blk && x>=frame && x<frame+8) c = 7;
                GPIO_OUT = SYNC_HI | (c<<PIN_R); /* one pixel */
            }
        }
        frame += 2; if (frame >= 288) frame = 0;
    }
    return 0;
}
