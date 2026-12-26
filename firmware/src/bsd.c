/* NodeMCU PC — 2.11BSD-style SERIAL CONSOLE (real ESP8266 machine code, 80 MHz).
 *
 * A throwback to the 2nd Berkeley Software Distribution: a Unix login + Bourne
 * shell whose INPUT AND OUTPUT are entirely on UART0 (115200 8N1), with a
 * bit-level serial line (see the demo's strict UART terminal).  The same text
 * is mirrored to the VGA framebuffer (per-scanline timer-ISR scan-out) so the
 * machine has a native display too.
 *
 * Console line discipline: CR or LF ends a line; BS/DEL erases a char; ^U kills
 * the line; ^C aborts; ^D at an empty line logs out.  Commands are a small,
 * era-flavoured set operating on an in-ROM "filesystem". */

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
#define LINE_CYCLES 2560u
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

/* ---------------- UART0 (115200 8N1) ---------------- */
static void uart_init(void){ UART_CLKDIV = 694u; }
static void uart_putc(int ch){
    while(((UART_STATUS >> 16) & 0xFF) >= 126) { }
    UART_FIFO = (unsigned)(ch & 0xFF);
}
static int uart_getc(void){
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
    else if(ch==7){ }                              /* BEL: ignored */
    else { screen[cy][cx]=(unsigned char)ch; if(++cx>=COLS){ cx=0; cy++; } }
    if(cy>=ROWS) scr_scroll();
}

/* write to BOTH the VGA console and the serial line */
static void bothc(int ch){ scr_putc(ch); uart_putc(ch); }
static void boths(const char *s){ while(*s) bothc(*s++); }
static void print_u(unsigned v){
    char b[12]; int n=0;
    if(!v){ bothc('0'); return; }
    while(v){ int q=0; while(v>=10){ v-=10; q++; } b[n++]=(char)('0'+(int)v); v=(unsigned)q; }
    while(n) bothc(b[--n]);
}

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
    if((fcount & 32)==0){                          /* blinking block cursor */
        unsigned char *row=vga_fb[cy*16+14]+cx*8;
        for(gx=0;gx<8;gx++) row[gx]=7;
    }
}

/* ---------------- tiny string helpers ---------------- */
static int streq(const char *a, const char *b){ while(*a && *a==*b){ a++; b++; } return *a==*b; }

/* ---------------- in-ROM "filesystem" ---------------- */
typedef struct { const char *path; const char *body; } File;
static const File files[] = {
    { "/etc/motd",   "Welcome to 2.11 BSD UNIX on the NodeMCU PC.\r\n" },
    { "/etc/passwd", "root::0:0:Operator:/:/bin/sh\r\n" },
    { "/vmunix",     "<binary image: 2.11BSD kernel>\r\n" },
    { "/bin/sh",     "<binary image: the Bourne shell>\r\n" },
    { "/dev/console","<character special device>\r\n" },
    { "/usr/readme", "This is not a real VAX, just a very small ESP8266.\r\n" }
};
#define NFILES ((int)(sizeof(files)/sizeof(files[0])))

/* ---------------- shell commands ---------------- */
static const char *cmd_help =
    "cat file    copy a file to stdout\r\n"
    "clear       clear the screen\r\n"
    "date        show the time\r\n"
    "echo text   write text\r\n"
    "help        this list\r\n"
    "ls          list files\r\n"
    "man cmd     manual for a command\r\n"
    "mem         memory usage\r\n"
    "ps          process status\r\n"
    "sync        flush filesystems\r\n"
    "uname [-a]  system name\r\n"
    "uptime      time since boot\r\n"
    "who         who is logged in\r\n"
    "logout      end the session (or ^D)\r\n";

static void cmd_cat(char *arg){
    int i;
    if(!arg[0]){ boths("cat: missing operand\r\n"); return; }
    for(i=0;i<NFILES;i++) if(streq(arg, files[i].path)){ boths(files[i].body); return; }
    boths("cat: "); boths(arg); boths(": No such file or directory\r\n");
}
static void cmd_date(void){
    boths("Fri Dec 26 03:14:07 PST 2026\r\n");
}
static void cmd_uptime(void){
    unsigned secs=0, t=fcount;
    while(t>=60){ t-=60; secs++; }
    boths(" 3:14AM  up ");
    print_u(secs);
    boths(" secs ("); print_u(fcount); boths(" frames)\r\n");
}
static void cmd_uname(char *arg){
    if(arg[0]) boths("2.11 BSD UNIX node 2.11 #1: PGA-11\r\n");
    else boths("2.11 BSD UNIX\r\n");
}
static void cmd_who(void){
    boths("root     tty00     Dec 26 03:14\r\n");
}
static void cmd_mem(void){
    boths("real mem  = 65536\r\n");
    boths("avail mem = 51200\r\n");
    boths("buffers   = 512 x 512\r\n");
}
static void cmd_ps(void){
    boths(" PID TT STAT  TIME COMMAND\r\n");
    boths("   1  0  I     0:04 /etc/init\r\n");
    boths("  27  0  S     0:02 /etc/getty tty00\r\n");
    boths("  40  0  R     0:00 /bin/sh\r\n");
}
static void cmd_sync(void){
    boths("syncing disks... done\r\n");
}
static void cmd_man(char *arg){
    if(!arg[0]){ boths("usage: man command\r\n"); return; }
    if(streq(arg,"ls"))          boths("LS(1)  list directory contents\r\n");
    else if(streq(arg,"cat"))    boths("CAT(1)  concatenate and print files\r\n");
    else if(streq(arg,"echo"))   boths("ECHO(1)  echo arguments\r\n");
    else if(streq(arg,"uname"))  boths("UNAME(1)  print system name\r\n");
    else { boths("No manual entry for "); boths(arg); boths("\r\n"); }
}

static void welcome(void){
    scr_clear();
    boths("\r\n2.11 BSD UNIX #1: Fri Dec 26 03:14:07 PST 2026\r\n");
    boths("Copyright (c) 1980, 1986, 1989, 1992, 1993\r\n");
    boths("    The Regents of the University of California.\r\n");
    boths("    All rights reserved.\r\n\r\n");
    boths("real mem  = 65536\r\n");
    boths("avail mem = 51200 (256 buffers)\r\n\r\n");
}

/* run a shell command line (already space-split on first token) */
static void run_cmd(char *l){
    char *arg = l;
    while(*arg && *arg!=' ') arg++;
    if(*arg==' '){ *arg=0; arg++; while(*arg==' ') arg++; }

    if(!l[0]) return;
    if(streq(l,"help"))       boths(cmd_help);
    else if(streq(l,"ls"))    { int i; for(i=0;i<NFILES;i++){ boths(files[i].path); boths("\r\n"); } }
    else if(streq(l,"cat"))   cmd_cat(arg);
    else if(streq(l,"echo"))  { boths(arg); boths("\r\n"); }
    else if(streq(l,"date"))  cmd_date();
    else if(streq(l,"uptime"))cmd_uptime();
    else if(streq(l,"uname")) cmd_uname(arg);
    else if(streq(l,"who"))   cmd_who();
    else if(streq(l,"mem"))   cmd_mem();
    else if(streq(l,"ps"))    cmd_ps();
    else if(streq(l,"sync"))  cmd_sync();
    else if(streq(l,"man"))   cmd_man(arg);
    else if(streq(l,"clear")) scr_clear();
    else if(streq(l,"pwd"))   boths("/\r\n");
    else if(streq(l,"cd"))    boths("");          /* no-op */
    else { boths(l); boths(": command not found\r\n"); }
}

/* ---------------- line editor ---------------- */
static char line[COLS*2];
static int linelen;

static void prompt(void){ boths("node# "); }

static int session(void){                          /* returns 0 on logout */
    linelen=0;
    prompt();
    for(;;){
        int ch;
        while((ch = uart_getc()) < 0) render();
        if(ch=='\r' || ch=='\n'){
            boths("\r\n");
            line[linelen]=0;
            if(streq(line,"logout") || streq(line,"exit")){ boths("logout\r\n"); return 0; }
            run_cmd(line);
            linelen=0;
            prompt();
        } else if(ch==8 || ch==127){
            if(linelen>0){ linelen--; boths("\b \b"); }
        } else if(ch==0x15){                        /* ^U kill line */
            while(linelen>0){ linelen--; boths("\b \b"); }
        } else if(ch==0x03){                        /* ^C abort */
            boths("^C\r\n"); linelen=0; prompt();
        } else if(ch==0x04){                        /* ^D */
            if(linelen==0){ boths("\r\n"); return 0; }
        } else if(ch>=32 && ch<127){
            if(linelen<COLS*2-1){ line[linelen++]=(char)ch; bothc(ch); }
        }
    }
}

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
    welcome();

    for(;;){
        /* login: */
        boths("login: ");
        linelen=0;
        for(;;){
            int ch;
            while((ch = uart_getc()) < 0) render();
            if(ch=='\r' || ch=='\n'){ boths("\r\n"); line[linelen]=0; break; }
            else if(ch==8||ch==127){ if(linelen>0){ linelen--; boths("\b \b"); } }
            else if(ch==0x15){ while(linelen>0){ linelen--; boths("\b \b"); } }
            else if(ch>=32 && ch<127){ if(linelen<COLS-1){ line[linelen++]=(char)ch; bothc(ch); } }
        }
        boths("Last login: Fri Dec 26 03:13:52 on tty00\r\n\r\n");
        session();
    }
    return 0;
}
