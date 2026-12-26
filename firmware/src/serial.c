/* NodeMCU PC — SERIAL console (real ESP8266 machine code, 80 MHz).
 *
 * A serial terminal demo: drives UART0 at 115200 8N1 (UART_CLKDIV = 80MHz/115200)
 * and mirrors the same 40x15 text console to the VGA framebuffer (per-scanline
 * timer-ISR scan-out, same engine as ddfighter.c).  On boot it prints a banner
 * over the wire; typed characters are received (polled RX FIFO), echoed back,
 * and shown on screen.  Works with the demo's strict UART + terminal panel. */

extern const unsigned char font[95 * 16];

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

#define UART_FIFO   (*(volatile unsigned*)0x60000000)
#define UART_CLKDIV (*(volatile unsigned*)0x60000014)
#define UART_STATUS (*(volatile unsigned*)0x6000001C)

#define SW 320
#define SH 240

#define FRC1_LOAD  (*(volatile unsigned*)0x60000600)
#define FRC1_CTRL  (*(volatile unsigned*)0x60000608)
#define FRC1_INT   (*(volatile unsigned*)0x6000060C)
#define LINE_CYCLES 2560u         /* 32 us @ 80 MHz -> 640x480@60 */
#define LINES 525

static unsigned char vga_fb[SH][SW];
static volatile int vline;
static volatile unsigned fcount;

extern char _vectors[];

static inline unsigned rd_ccount(void){ unsigned c; __asm__ volatile("rsr.ccount %0":"=a"(c)); return c; }
static inline void wait_cycles(unsigned n){ unsigned t=rd_ccount(); while((unsigned)(rd_ccount()-t)<n); }

void isr_body(void){
    FRC1_INT = 1;
    int l = vline;
    if(l==490) GPIO_W1TC=(1u<<PIN_VS);
    else if(l==492) GPIO_W1TS=(1u<<PIN_VS);
    GPIO_W1TC=(1u<<PIN_HS);
    wait_cycles(160);
    GPIO_W1TS=(1u<<PIN_HS);
    if(l<SH){
        const unsigned char *p=vga_fb[l];
        int x=0;
        wait_cycles(300);                         /* skip the 144-px back porch */
        while(x<SW){
            unsigned a=p[x],b=p[x+1],c=p[x+2],d=p[x+3]; x+=4;
            GPIO_OUT=SYNC_HI|(a<<PIN_R);
            GPIO_OUT=SYNC_HI|(b<<PIN_R);
            GPIO_OUT=SYNC_HI|(c<<PIN_R);
            GPIO_OUT=SYNC_HI|(d<<PIN_R);
        }
        GPIO_OUT=SYNC_HI;
    }
    if(l==0) fcount++;
    vline = (l+1<LINES) ? l+1 : 0;
}

/* ---------------- UART0 ----------------
 * STRICT UART model sense: UART_CLKDIV = APB/baud.  At 80 MHz, 115200 baud
 * needs divisor 694 (80e6/115200 = 694.4 -> effective 115273 baud). */
static void uart_init(void){ UART_CLKDIV = 694u; }
static void uart_putc(int ch){
    while(((UART_STATUS >> 16) & 0xFF) >= 126) { }   /* wait for TX room */
    UART_FIFO = (unsigned)(ch & 0xFF);
}
static int uart_getc(void){                          /* -1 if none */                          /* -1 if none */
    if((UART_STATUS & 0xFF) == 0) return -1;
    return (int)(UART_FIFO & 0xFF);
}

/* ---------------- text console (40x15) ---------------- */
#define COLS 40
#define ROWS 15
static unsigned char screen[ROWS][COLS];
static int cy, cx;

static void scr_clear(void){ int r,c; for(r=0;r<ROWS;r++) for(c=0;c<COLS;c++) screen[r][c]=' '; cy=cx=0; }
static void scr_scroll(void){
    int r,c;
    for(r=0;r<ROWS-1;r++) for(c=0;c<COLS;c++) screen[r][c]=screen[r+1][c];
    for(c=0;c<COLS;c++) screen[ROWS-1][c]=' ';
    cy=ROWS-1;
}
static void scr_putc(int ch){
    if(ch=='\r'){ cx=0; }
    else if(ch=='\n'){ cx=0; cy++; }
    else if(ch==8||ch==127){ if(cx>0){ cx--; screen[cy][cx]=' '; } }
    else { screen[cy][cx]=(unsigned char)ch; if(++cx>=COLS){ cx=0; cy++; } }
    if(cy>=ROWS) scr_scroll();
}

/* print to BOTH the console and the serial line */
static void bothc(int ch){ scr_putc(ch); uart_putc(ch); }
static void boths(const char *s){ while(*s) bothc(*s++); }

static void render(void){
    int r,c,gy,gx;
    for(r=0;r<ROWS;r++){
        for(c=0;c<COLS;c++){
            int ch=screen[r][c]; if(ch<32||ch>126) ch=' ';
            const unsigned char *g=font+(ch-32)*16;
            for(gy=0;gy<16;gy++){
                unsigned bits=g[gy];
                unsigned char *row=vga_fb[r*16+gy]+c*8;
                for(gx=0;gx<8;gx++) row[gx]=((bits>>(7-gx))&1)?7:0;
            }
        }
    }
    /* blinking cursor (underscore) on the VGA screen */
    if((fcount & 32)==0){
        unsigned char *row=vga_fb[cy*16+14]+cx*8;
        for(gx=0;gx<8;gx++) row[gx]=7;
    }
}

static char line[COLS];
static int linelen;

int main(void){
    GPIO_EN=(1u<<PIN_R)|(1u<<PIN_G)|(1u<<PIN_B)|(1u<<PIN_HS)|(1u<<PIN_VS);
    GPIO_OUT=SYNC_HI;

    __asm__ volatile("wsr.vecbase %0" : : "a"(_vectors));
    __asm__ volatile("wsr.ps %0" : : "a"(0));
    FRC1_LOAD=LINE_CYCLES;
    FRC1_CTRL=0x40u|0x80u;
    vline=0; fcount=0;
    __asm__ volatile("wsr.intenable %0" : : "a"(1u));

    uart_init();
    scr_clear();
    linelen=0;

    boths("NodeMCU PC  SERIAL CONSOLE v1.0\r\n");
    boths("UART0 115200 8N1  CLKDIV=694\r\n");
    boths("Type + Enter; input is echoed.\r\n\n");
    boths("serial> ");

    for(;;){
        int ch;
        while((ch = uart_getc()) >= 0){
            if(ch=='\r' || ch=='\n'){
                boths("\r\n");
                boths("  echo: ");
                { int i; for(i=0;i<linelen;i++) bothc(line[i]); }
                boths("\r\nserial> ");
                linelen=0;
            } else if(ch==8 || ch==127){
                if(linelen>0){ linelen--; boths("\b \b"); }
            } else if(ch>=32 && ch<127){
                if(linelen<COLS-1){ line[linelen++]=(char)ch; bothc(ch); }
            }
        }
        render();
    }
    return 0;
}
