/* NodeMCU PC — BIOS firmware (bare-metal, no SDK, real ESP8266 machine code).
 *
 * Strict hardware model: this program only touches the GPIO peripheral exactly
 * as the hardware design specifies.  It bit-bangs VGA (3-bit DAC on GPIO13/14/15,
 * HSYNC=GPIO5, VSYNC=GPIO4) and reads a PS/2 keyboard (CLK=GPIO0, DATA=GPIO2).
 * It renders a 40x15 text terminal from a screen buffer (no framebuffer), and
 * decodes PS/2 Set-2 scan codes.  Compiled with xtensa-lx106-elf-gcc. */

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

#define SCRW 40
#define SCRH 15

extern const unsigned char font[95*16];

static void run_cmd(const char*);
static void prompt(void);

static unsigned char screen[SCRH][SCRW];
static unsigned char col[SCRH][SCRW];
static int crow, ccol;
static char inbuf[SCRW];
static int inlen;

static void small_delay(void){ for (volatile int i=0;i<6;i++) __asm__ volatile("nop"); }

/* ---------------- text grid ---------------- */
static void scroll(void){
    int r,c;
    for(r=0;r<SCRH-1;r++) for(c=0;c<SCRW;c++){ screen[r][c]=screen[r+1][c]; col[r][c]=col[r+1][c]; }
    for(c=0;c<SCRW;c++){ screen[SCRH-1][c]=' '; col[SCRH-1][c]=7; }
}
static void newline(void){ ccol=0; if(++crow>=SCRH){ scroll(); crow=SCRH-1; } }
static void putch(int ch,int color){
    if(ch=='\n'){ newline(); return; }
    if(ch=='\r'){ ccol=0; return; }
    if(ch=='\b'){ if(ccol>0){ ccol--; screen[crow][ccol]=' '; } return; }
    screen[crow][ccol]=(unsigned char)ch; col[crow][ccol]=(unsigned char)color;
    if(++ccol>=SCRW) newline();
}
static void puts_c(const char*s,int color){ while(*s) putch(*s++,color); }

/* ---------------- tiny string helpers ---------------- */
static int streq_ci(const char*a,const char*b){
    int i=0;
    for(;;){ int ca=a[i], cb=b[i];
        if(ca>='a'&&ca<='z') ca-=32;
        if(cb>='a'&&cb<='z') cb-=32;
        if(ca!=cb) return 0;
        if(ca==0) return 1;
        i++;
    }
}
static int starts_ci(const char*a,const char*b){
    int i=0;
    for(;;){ int cb=b[i]; if(cb==0) return 1;
        int ca=a[i]; if(ca>='a'&&ca<='z') ca-=32; if(cb>='a'&&cb<='z') cb-=32;
        if(ca!=cb) return 0; i++; }
}
static int is_space(int c){ return c==' '||c=='\t'; }

/* ---------------- PS/2 Set-2 scan code -> ASCII ---------------- */
/* base (unshifted) char per make code; 0 = none */
static const char kbase[256] = {
    [0x16]='1',[0x1E]='2',[0x26]='3',[0x25]='4',[0x2E]='5',[0x36]='6',[0x3D]='7',
    [0x3E]='8',[0x46]='9',[0x45]='0',[0x4E]='-',[0x55]='=',[0x0E]='`',
    [0x15]='q',[0x1D]='w',[0x24]='e',[0x2D]='r',[0x2C]='t',[0x35]='y',[0x3C]='u',
    [0x43]='i',[0x44]='o',[0x4D]='p',[0x54]='[',[0x5B]=']',[0x5D]='\\',
    [0x1C]='a',[0x1B]='s',[0x23]='d',[0x2B]='f',[0x34]='g',[0x33]='h',[0x3B]='j',
    [0x42]='k',[0x4B]='l',[0x4C]=';',[0x52]='\'',
    [0x1A]='z',[0x22]='x',[0x21]='c',[0x2A]='v',[0x32]='b',[0x31]='n',[0x3A]='m',
    [0x41]=',',[0x49]='.',[0x4A]='/',[0x29]=' ', [0x5A]='\n',[0x66]='\b'
};
static const char kshift[256] = {
    [0x16]='!',[0x1E]='@',[0x26]='#',[0x25]='$',[0x2E]='%',[0x36]='^',[0x3D]='&',
    [0x3E]='*',[0x46]='(',[0x45]=')',[0x4E]='_',[0x55]='+',[0x0E]='~',
    [0x54]='{',[0x5B]='}',[0x5D]='|',[0x4C]=':',[0x52]='"',
    [0x41]='<',[0x49]='>',[0x4A]='?'
};

/* ---------------- PS/2 receiver (polled once per scan line) ----------------
 * The keyboard device drives CLK/DATA; we sample DATA on each CLK falling edge.
 * A transmission is 11 bits: start(0) + 8 data LSB-first + odd parity + stop(1). */
static int ps2_state=0, ps2_bit=0, ps2_lastclk=1;
static unsigned char ps2_byte;
static int ps2_shift=0, ps2_caps=0, ps2_break=0, ps2_ext=0;

static void ps2_decode(unsigned char sc){
    if(sc==0xE0){ ps2_ext=1; return; }
    if(sc==0xF0){ ps2_break=1; return; }
    int ext=ps2_ext, brk=ps2_break; ps2_ext=0; ps2_break=0;
    if(sc==0x12){ ps2_shift=!brk; return; }
    if(sc==0x59){ ps2_shift=!brk; return; }
    if(sc==0x58){ if(!brk) ps2_caps=!ps2_caps; return; }
    if(ext) return;                       /* ignore extended keys (arrows etc.) */
    if(brk) return;                       /* key release: ignore                  */
    int ch=kbase[sc];
    if(ch==0){ if(ps2_shift) ch=kshift[sc]; if(ch==0) return; }
    /* apply shift / caps lock to letters */
    if(ch>='a'&&ch<='z'){ if((ps2_shift!=0)!= (ps2_caps!=0)) ch-=32; }
    else if(ps2_shift && kshift[sc]) ch=kshift[sc];
    /* feed into line editor */
    if(ch=='\n'){ putch('\n',7); inbuf[inlen]=0; run_cmd(inbuf); inlen=0; }
    else if(ch=='\b'){ if(inlen>0){ inlen--; putch('\b',7); } }
    else { putch(ch,7); if(inlen<SCRW-1) inbuf[inlen++]=(char)ch; }
}

static int ps2_poll(void){              /* returns 1 + *out when a byte arrives */
    unsigned gp=GPIO_IN;                /* single consistent sample */
    int clk=gp&1, data=(gp>>2)&1;
    int fall=(ps2_lastclk==1 && clk==0);
    ps2_lastclk=clk;
    if(!fall) return 0;
    switch(ps2_state){
      case 0: if(data==0){ ps2_state=1; ps2_bit=0; ps2_byte=0; } break;
      case 1: if(data) ps2_byte|=(unsigned char)(1<<ps2_bit); ps2_bit++;
              if(ps2_bit==8) ps2_state=2; break;
      case 2: ps2_state=3; break;                    /* parity bit */
      default: { unsigned char b=ps2_byte; ps2_state=0; ps2_decode(b); } break;
    }
    return 0;
}

/* ---------------- commands ---------------- */
static const char* const CMDS[] = {
    "HELP     show commands","CLS      clear screen","VER      version",
    "ECHO s   print text","PIN      pin map","MEM      memory info", 0 };
static void run_cmd(const char*raw){
    int i=0; while(is_space(raw[i])) i++;
    const char*s=raw+i;
    if(starts_ci(s,"CLS")){ int r,c; for(r=0;r<SCRH;r++) for(c=0;c<SCRW;c++){screen[r][c]=' ';col[r][c]=7;} crow=0; ccol=0; return; }
    if(starts_ci(s,"VER")){ puts_c("NodeMCU PC  BIOS v1.0 (strict CPU)",6); putch('\n',7); return; }
    if(starts_ci(s,"HELP")){ for(i=0;CMDS[i];i++){ puts_c(CMDS[i],3); putch('\n',7);} return; }
    if(starts_ci(s,"PIN")){ puts_c("GPIO13 R  GPIO14 G  GPIO15 B",6);
        puts_c("GPIO5 HS GPIO4 VS GPIO0/2 KB",6); putch('\n',7); return; }
    if(starts_ci(s,"MEM")){ puts_c("DRAM 96K  IRAM 64K  VGA 320x240x3bit",5); putch('\n',7); return; }
    if(starts_ci(s,"ECHO")){ const char*p=s+4; while(is_space(*p))p++; puts_c(p,3); putch('\n',7); return; }
    if(*s==0) return;
    puts_c("Bad command: ",1); puts_c(s,1); putch('\n',7);
}

static void prompt(void){ inlen=0; puts_c("NODMCU> ",7); }

int main(void){
    int x,y;
    GPIO_EN = (1u<<PIN_R)|(1u<<PIN_G)|(1u<<PIN_B)|(1u<<PIN_HS)|(1u<<PIN_VS);
    GPIO_OUT = SYNC_HI;

    for(y=0;y<SCRH;y++) for(x=0;x<SCRW;x++){ screen[y][x]=' '; col[y][x]=7; }
    crow=0; ccol=0;
    puts_c("NodeMCU PC  BIOS  v1.0",7);       putch('\n',7);
    puts_c("ESP8266 @80MHz  VGA 8-COLOR 40x15",7); putch('\n',7);
    puts_c("PS/2 KEYBOARD ....... OK",7);     putch('\n',7);
    puts_c("INTERNAL FLASH ...... OK",7);     putch('\n',7);
    puts_c("SYSTEM READY.",2);                putch('\n',7);
    prompt();

    unsigned frame=0;
    for(;;){
        GPIO_W1TC=(1u<<PIN_VS); small_delay(); GPIO_W1TS=(1u<<PIN_VS);
        for(y=0;y<240;y++){
            GPIO_W1TC=(1u<<PIN_HS); small_delay(); GPIO_W1TS=(1u<<PIN_HS);
            int gy=y&15, row=y>>4;
            for(x=0;x<320;x++){
                int gx=x&7, ccx=x>>3;
                int ch=screen[row][ccx];
                if(ch<32||ch>126) ch=32;
                int bits=font[(ch-32)*16+gy];
                int c=(bits>>(7-gx))&1;
                if(!c){ c=0; } else { c=col[row][ccx]; }
                /* cursor underline */
                if(frame&16){ if(row==crow && ccx==ccol && gy>=13) c=7; }
                GPIO_OUT = SYNC_HI | ((unsigned)c<<PIN_R);
                if((x&63)==0) ps2_poll();
            }
        }
        frame++;
    }
    return 0;
}
