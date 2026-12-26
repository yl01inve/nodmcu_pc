/* NodeMCU PC — MINI-UNIX: a small but *real* UNIX-like system, all real ESP8266
 * machine code running on the strict CPU.  INPUT AND OUTPUT are on UART0.
 *
 * Nothing here is canned: there is a genuine in-RAM filesystem you can create /
 * write / read / delete, a real shell (tokeniser, ';' sequencing, '|' pipes and
 * '>' redirection), and real commands (ls/cat/echo/rm/cp/mv/wc/grep/head/ed/...)
 * that compute their output from live state.  A software clock advances, a real
 * process table is maintained, df/mem report the actual filesystem usage.
 *
 * The text console is mirrored to the VGA framebuffer (timer-ISR scan-out). */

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
        wait_cycles(300);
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

/* ---------------- UART0 115200 8N1 ---------------- */
static void uart_init(void){ UART_CLKDIV = 694u; }
static void uart_putc(int ch){ while(((UART_STATUS >> 16) & 0xFF) >= 126) { } UART_FIFO=(unsigned)(ch&0xFF); }
static int  uart_getc(void){ if((UART_STATUS & 0xFF)==0) return -1; return (int)(UART_FIFO & 0xFF); }

/* ---------------- text console (40x15, mirrored to VGA) ---------------- */
#define COLS 40
#define ROWS 15
static unsigned char screen[ROWS][COLS];
static int cy, cx;
static int cur_on = 1;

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
    else if(ch==7){ }
    else { screen[cy][cx]=(unsigned char)ch; if(++cx>=COLS){ cx=0; cy++; } }
    if(cy>=ROWS) scr_scroll();
}
static void cons_out(int ch){ scr_putc(ch); uart_putc(ch); }

static void render(void){
    int r,c,gy,gx;
    for(r=0;r<ROWS;r++) for(c=0;c<COLS;c++){
        int ch=screen[r][c]; if(ch<32||ch>126) ch=' ';
        const unsigned char *g=font+(ch-32)*16;
        for(gy=0;gy<16;gy++){
            unsigned bits=g[gy];
            unsigned char *row=vga_fb[r*16+gy]+c*8;
            for(gx=0;gx<8;gx++) row[gx]=((bits>>(7-gx))&1)?7:0;
        }
    }
    if(cur_on && (fcount & 32)==0){
        unsigned char *row=vga_fb[cy*16+14]+cx*8;
        for(gx=0;gx<8;gx++) row[gx]=7;
    }
}

/* ---------------- string helpers (no libc) ---------------- */
static int slen(const char*s){ int n=0; while(s[n]) n++; return n; }
static int streq(const char*a,const char*b){ while(*a&&*a==*b){a++;b++;} return *a==*b; }
static char* fchar(char*s,int c){ while(*s && *s!=c) s++; return (*s==c)?s:(char*)0; }
static int contains(const char*l,const char*p){
    if(!*p) return 1;
    for(; *l; l++){ const char*a=l,*b=p; while(*a&&*b&&*a==*b){a++;b++;} if(!*b) return 1; }
    return 0;
}

/* ---------------- filesystem (real, in RAM) ---------------- */
#define NFILES 14
#define FNAME  14
#define FMAX   512
static char  fname[NFILES][FNAME];
static short flen[NFILES];
static unsigned char fdata[NFILES][FMAX];

static int fs_find(const char*name){ int i; for(i=0;i<NFILES;i++) if(fname[i][0] && streq(fname[i],name)) return i; return -1; }
static int fs_create(const char*name){
    int i;
    if(fs_find(name)>=0) return -2;                         /* exist */
    for(i=0;i<NFILES;i++) if(!fname[i][0]){ int j=0; while(name[j] && j<FNAME-1){ fname[i][j]=name[j]; j++; } fname[i][j]=0; flen[i]=0; return i; }
    return -1;
}
static int fs_remove(int i){ fname[i][0]=0; flen[i]=0; return 0; }
static int fs_used(void){ int i,n=0; for(i=0;i<NFILES;i++) if(fname[i][0]) n+=flen[i]; return n; }

static void fs_seed(const char*name,const char*body){
    int i=fs_create(name), j; if(i<0) return;
    for(j=0; body[j] && j<FMAX; j++) fdata[i][j]=(unsigned char)body[j];
    flen[i]=(short)j;
}

/* ---------------- stdio abstraction (real redirection) ---------------- */
static int out_bufmode; static unsigned char *out_buf; static int out_len, out_cap, out_fi;
static int in_bufmode;  static unsigned char *in_buf;  static int in_pos, in_len;

static void out_ch(int c){
    if(out_bufmode){ if(out_len<out_cap) out_buf[out_len++]=(unsigned char)c; return; }
    cons_out(c);
}
static void out_s(const char*s){ while(*s) out_ch(*s++); }
static void out_uint(unsigned v){
    char b[12]; int n=0;
    if(!v){ out_ch('0'); return; }
    while(v){ int q=0; while(v>=10){ v-=10; q++; } b[n++]=(char)('0'+(int)v); v=(unsigned)q; }
    while(n) out_ch(b[--n]);
}
static void out_2d(unsigned v){ if(v<10) out_ch('0'); out_uint(v); }

static int kbd_getc(void){ int ch; while((ch=uart_getc())<0) render(); return ch; }
static int in_ch(void){
    if(in_bufmode){ if(in_pos<in_len) return (int)(in_buf[in_pos++] & 0xFF); return -1; }
    { int c=kbd_getc(); return (c==4)? -1 : c; }
}
static void in_from_file(int fi){ in_bufmode=1; in_buf=fdata[fi]; in_pos=0; in_len=flen[fi]; }

/* read a line from the keyboard with editing (used by shell + ed) */
static int read_line(char*buf,int cap){
    int n=0, ch;
    for(;;){
        ch=kbd_getc();
        if(ch=='\r'||ch=='\n'){ cons_out('\r'); cons_out('\n'); buf[n]=0; return n; }
        if(ch==8||ch==127){ if(n>0){ n--; out_s("\b \b"); } continue; }
        if(ch==0x15){ while(n>0){ n--; out_s("\b \b"); } continue; }
        if(ch>=32 && ch<127){ if(n<cap-1){ buf[n++]=(char)ch; out_ch(ch); } }
    }
}

/* ---------------- process table (real) ---------------- */
#define NPROC 6
struct Proc { int pid; char state; char name[10]; };
static struct Proc procs[NPROC];
static int nproc, nextpid;

static int proc_add(const char*name, int state){
    int i;
    for(i=0;i<nproc;i++) if(!procs[i].pid) break;
    if(i>=nproc){ if(nproc>=NPROC) return 0; i=nproc++; }
    procs[i].pid=++nextpid; procs[i].state=(char)state;
    { int j=0; while(name[j]&&j<9){ procs[i].name[j]=name[j]; j++; } procs[i].name[j]=0; }
    return procs[i].pid;
}
static void proc_del_pid(int pid){ int i; for(i=0;i<nproc;i++) if(procs[i].pid==pid){ procs[i].pid=0; } }

/* ---------------- shell commands ---------------- */
static char *tok[16]; static int tokc;

static void cmd_ls(void){ int i; for(i=0;i<NFILES;i++) if(fname[i][0]){ out_s(fname[i]); out_ch('\r'); out_ch('\n'); } }

static void cmd_cat(void){
    if(tokc>1){ int k; for(k=1;k<tokc;k++){ int fi=fs_find(tok[k]); if(fi<0){ out_s("cat: "); out_s(tok[k]); out_s(": No such file\r\n"); } else { int j; for(j=0;j<flen[fi];j++) out_ch(fdata[fi][j]); } } }
    else { int c; while((c=in_ch())>=0) out_ch(c); }
}
static void cmd_echo(void){
    int k; for(k=1;k<tokc;k++){ if(k>1) out_ch(' '); out_s(tok[k]); } out_ch('\r'); out_ch('\n');
}
static void cmd_rm(void){
    if(tokc<2){ out_s("rm: missing operand\r\n"); return; }
    { int fi=fs_find(tok[1]); if(fi<0){ out_s("rm: "); out_s(tok[1]); out_s(": No such file\r\n"); } else fs_remove(fi); }
}
static void cmd_cp(void){
    if(tokc<3){ out_s("usage: cp src dst\r\n"); return; }
    { int s=fs_find(tok[1]); if(s<0){ out_s("cp: cannot open "); out_s(tok[1]); out_s("\r\n"); return; }
      { int d=fs_create(tok[2]); if(d<0){ out_s("cp: cannot create "); out_s(tok[2]); out_s("\r\n"); return; }
        { int j; for(j=0;j<flen[s] && j<FMAX;j++) fdata[d][j]=fdata[s][j]; flen[d]=flen[s]; } } }
}
static void cmd_mv(void){
    if(tokc<3){ out_s("usage: mv src dst\r\n"); return; }
    { int s=fs_find(tok[1]); if(s<0){ out_s("mv: cannot open "); out_s(tok[1]); out_s("\r\n"); return; }
      { int d=fs_create(tok[2]); if(d<0){ out_s("mv: cannot create "); out_s(tok[2]); out_s("\r\n"); return; }
        { int j; for(j=0;j<flen[s] && j<FMAX;j++) fdata[d][j]=fdata[s][j]; flen[d]=flen[s]; fs_remove(s); } } }
}
static void cmd_wc(void){
    unsigned lines=0, words=0, bytes=0; int c, inw=0;
    if(tokc>1){ int fi=fs_find(tok[1]); if(fi<0){ out_s("wc: "); out_s(tok[1]); out_s(": No such file\r\n"); return; } in_from_file(fi); }
    while((c=in_ch())>=0){ bytes++; if(c=='\n') lines++; if(c==' '||c=='\n'||c=='\t'||c=='\r'){ inw=0; } else if(!inw){ inw=1; words++; } }
    in_bufmode=0;
    out_uint(lines); out_ch(' '); out_uint(words); out_ch(' '); out_uint(bytes); out_ch('\r'); out_ch('\n');
}
static void cmd_grep(void){
    char line[128]; int ln=0, c, fi=-1;
    if(tokc<2){ out_s("usage: grep pattern [file]\r\n"); return; }
    if(tokc>2){ fi=fs_find(tok[2]); if(fi<0){ out_s("grep: "); out_s(tok[2]); out_s(": No such file\r\n"); return; } in_from_file(fi); }
    for(;;){
        c=in_ch();
        if(c==-1 || c=='\n'){
            line[ln]=0;
            if(ln>0 && contains(line,tok[1])){ out_s(line); out_ch('\r'); out_ch('\n'); }
            ln=0;
            if(c==-1) break;
        } else if(c!='\r'){ if(ln<127) line[ln++]=(char)c; }
    }
    in_bufmode=0;
}
static void cmd_head(void){
    char line[128]; int ln=0, c, n=0, fi=-1;
    if(tokc>1){ fi=fs_find(tok[1]); if(fi<0){ out_s("head: "); out_s(tok[1]); out_s(": No such file\r\n"); return; } in_from_file(fi); }
    for(;;){
        c=in_ch();
        if(c==-1 || c=='\n'){
            line[ln]=0;
            if(ln>0){ out_s(line); out_ch('\r'); out_ch('\n'); n++; }
            ln=0;
            if(c==-1 || n>=10) break;
        } else if(c!='\r'){ if(ln<127) line[ln++]=(char)c; }
    }
    in_bufmode=0;
}
static void cmd_ps(void){
    int i; struct Proc *p;
    out_s(" PID TT STAT  TIME COMMAND\r\n");
    for(i=0;i<nproc;i++){
        p=&procs[i]; if(!p->pid) continue;
        out_ch(' '); if(p->pid<10) out_ch(' '); out_uint((unsigned)p->pid);
        out_s("  0  "); out_ch(p->state);
        out_s("     0:00 "); out_s(p->name); out_ch('\r'); out_ch('\n');
    }
}
static void clock_hms(unsigned *h,unsigned *m,unsigned *s){
    unsigned secs=0,t=fcount; while(t>=60){ t-=60; secs++; }
    unsigned hms = 3u*3600u + 14u*60u + 7u + secs;
    while(hms>=86400u) hms-=86400u;
    *h=0; while(hms>=3600u){ hms-=3600u; (*h)++; }
    *m=0; while(hms>=60u){ hms-=60u; (*m)++; }
    *s=hms;
}
static void cmd_date(void){
    unsigned h,m,s; clock_hms(&h,&m,&s);
    out_s("Fri Dec 26 "); out_2d(h); out_ch(':'); out_2d(m); out_ch(':'); out_2d(s); out_s(" PST 2026\r\n");
}
static void cmd_uptime(void){
    unsigned secs=0,t=fcount; while(t>=60){ t-=60; secs++; }
    out_s(" 3:14AM  up "); out_uint(secs); out_s(" secs ("); out_uint(fcount); out_s(" frames)\r\n");
}
static void cmd_uname(void){
    if(tokc>1) out_s("2.11 BSD mini-UNIX node 2.11 #1: PGA-11\r\n");
    else out_s("2.11 BSD mini-UNIX\r\n");
}
static void cmd_who(void){
    unsigned h,m,s; clock_hms(&h,&m,&s);
    out_s("root     tty00     Dec 26 "); out_2d(h); out_ch(':'); out_2d(m); out_ch('\r'); out_ch('\n');
}
static void cmd_mem(void){
    unsigned fb = (unsigned)(SW*SH);
    unsigned used = (unsigned)fs_used();
    unsigned cap  = (unsigned)(NFILES*FMAX);
    out_s("framebuffer = "); out_uint(fb); out_s(" bytes\r\n");
    out_s("filesystem  = "); out_uint(used); out_s(" / "); out_uint(cap); out_s(" bytes\r\n");
    out_s("block size  = 512\r\n");
}
static unsigned blocks_of(int bytes){ int r=bytes,b=0; while(r>0){ r-=(r>=512)?512:r; b++; } return (unsigned)b; }
static void cmd_df(void){
    unsigned used=0, pct=0, t; int i;
    for(i=0;i<NFILES;i++) if(fname[i][0]) used += blocks_of(flen[i]);
    out_s("Filesystem  512-blocks  Used  Avail Capacity\r\n");
    out_s("/dev/ram0          "); out_uint((unsigned)NFILES); out_s("     "); out_uint(used);
    t=used*100u; while(t>=NFILES){ t-=NFILES; pct++; }
    out_s("     "); out_uint((unsigned)NFILES-used); out_s("       "); out_uint(pct); out_s("%\r\n");
}
static void cmd_sync(void){ out_s("syncing... filesystem is memory resident\r\n"); }
static void cmd_clear(void){ scr_clear(); }
static void cmd_pwd(void){ out_s("/\r\n"); }
static void cmd_help(void){
    out_s("cat f     copy files to stdout     cp a b  copy\r\n");
    out_s("df        filesystem usage         echo s  write text\r\n");
    out_s("ed f      line editor              grep p f  search\r\n");
    out_s("head f    first 10 lines           help    this list\r\n");
    out_s("ls        list files               man c   manual\r\n");
    out_s("mem       memory usage             mv a b  rename\r\n");
    out_s("ps        process table            pwd     print dir\r\n");
    out_s("rm f      remove                   sync    flush\r\n");
    out_s("uname [-a] system name             uptime  time up\r\n");
    out_s("wc f      count lines/words/bytes  logout  end session\r\n");
    out_s("shell: a ; b   and   a | b   and   a > file\r\n");
}
static void cmd_man(void){
    if(tokc<2){ out_s("usage: man command\r\n"); return; }
    if(streq(tok[1],"ls")) out_s("LS(1)  list the files in the root directory\r\n");
    else if(streq(tok[1],"cat")) out_s("CAT(1)  concatenate and print files\r\n");
    else if(streq(tok[1],"ed")) out_s("ED(1)  line editor: a i c d p n w q, <n> line addr\r\n");
    else if(streq(tok[1],"echo")) out_s("ECHO(1)  write arguments to stdout\r\n");
    else if(streq(tok[1],"grep")) out_s("GREP(1)  print lines matching a pattern\r\n");
    else { out_s("No manual entry for "); out_s(tok[1]); out_s("\r\n"); }
}

/* ---------------- ed(1) : a small but real line editor ---------------- */
#define EDL 36
#define EDC 72
static char edl[EDL][EDC];
static int edn, edcur;

static void ed_load(int fi){
    int i=0, j=0, k; unsigned char c;
    edn=0;
    if(fi<0) return;
    for(k=0;k<flen[fi];k++){
        c=fdata[fi][k];
        if(c=='\n'){ if(i<EDL) edl[i][j]=0; if(i<EDL) i++; j=0; if(i>=EDL) break; }
        else if(c!='\r'){ if(j<EDC-1){ edl[i][j++]=(char)c; } }
    }
    if(j>0 && i<EDL){ edl[i][j]=0; i++; }
    edn=i;
    edcur = edn? edn : 0;                       /* current line ($) */
}
static void ed_save(int fi){
    int i,j; flen[fi]=0;
    for(i=0;i<edn;i++){
        for(j=0; edl[i][j]; j++){ if(flen[fi]<FMAX) fdata[fi][flen[fi]++]=(unsigned char)edl[i][j]; }
        if(flen[fi]<FMAX) fdata[fi][flen[fi]++]='\n';
    }
}
static void ed_insert(int after){               /* read lines until "." */
    char buf[EDC];
    int at = after? edcur : edcur-1;
    if(at<0) at=0;
    if(at>edn) at=edn;
    for(;;){
        read_line(buf, EDC);
        if(streq(buf,".")) break;
        if(edn>=EDL){ out_s("?\r\n"); break; }
        { int k; for(k=edn;k>at;k--){ int j; for(j=0;j<EDC;j++) edl[k][j]=edl[k-1][j]; } }
        { int j=0; while(buf[j] && j<EDC-1){ edl[at][j]=buf[j]; j++; } edl[at][j]=0; }
        edn++; at++; edcur=at;
    }
}
static void cmd_ed(void){
    int fi=-1; char buf[EDC];
    if(tokc>1){ fi=fs_find(tok[1]); if(fi<0){ fi=fs_create(tok[1]); if(fi<0){ out_s("ed: cannot open\r\n"); return; } } }
    ed_load(fi);
    if(fi>=0){ out_uint((unsigned)flen[fi]); out_s(" bytes\r\n"); }
    for(;;){
        read_line(buf, EDC);
        if(buf[0]>='0' && buf[0]<='9'){ int v=0, k=0; while(buf[k]>='0'&&buf[k]<='9'){ v=v*10+(buf[k]-'0'); k++; } edcur=v; if(k<slen(buf)&&buf[k]=='p'){ if(edcur>=1&&edcur<=edn) out_s(edl[edcur-1]); out_ch('\r'); out_ch('\n'); } continue; }
        if(streq(buf,"$p")||streq(buf,"$")){ if(edn>0) edcur=edn; if(streq(buf,"$p")&&edn>0){ out_s(edl[edn-1]); out_ch('\r'); out_ch('\n'); } continue; }
        if(streq(buf,"1p")){ edcur=1; if(edn>0){ out_s(edl[0]); out_ch('\r'); out_ch('\n'); } continue; }
        if(streq(buf,"1,$p")||streq(buf,"p")||streq(buf,",p")){ int i; for(i=0;i<edn;i++){ out_s(edl[i]); out_ch('\r'); out_ch('\n'); } continue; }
        if(streq(buf,"a")){ ed_insert(1); continue; }
        if(streq(buf,"i")){ ed_insert(0); continue; }
        if(streq(buf,"d")){ int k; if(edn==0||edcur<1){ out_s("?\r\n"); continue; } for(k=edcur-1;k<edn-1;k++){ int j; for(j=0;j<EDC;j++) edl[k][j]=edl[k+1][j]; } edn--; if(edcur>edn) edcur=edn; continue; }
        if(streq(buf,"w")){ if(fi<0){ out_s("?\r\n"); continue; } ed_save(fi); out_uint((unsigned)flen[fi]); out_s(" bytes written\r\n"); continue; }
        if(streq(buf,"q")) break;
        if(buf[0]==0) continue;
        out_s("?\r\n");
    }
}

static void exec_cmd(void){
    int pid;
    if(tokc==0) return;
    pid=proc_add(tok[0], 'R');
    if(streq(tok[0],"ls")) cmd_ls();
    else if(streq(tok[0],"cat")) cmd_cat();
    else if(streq(tok[0],"echo")) cmd_echo();
    else if(streq(tok[0],"rm")) cmd_rm();
    else if(streq(tok[0],"cp")) cmd_cp();
    else if(streq(tok[0],"mv")) cmd_mv();
    else if(streq(tok[0],"wc")) cmd_wc();
    else if(streq(tok[0],"grep")) cmd_grep();
    else if(streq(tok[0],"head")) cmd_head();
    else if(streq(tok[0],"ed")) cmd_ed();
    else if(streq(tok[0],"ps")) cmd_ps();
    else if(streq(tok[0],"date")) cmd_date();
    else if(streq(tok[0],"uptime")) cmd_uptime();
    else if(streq(tok[0],"uname")) cmd_uname();
    else if(streq(tok[0],"who")) cmd_who();
    else if(streq(tok[0],"mem")) cmd_mem();
    else if(streq(tok[0],"df")) cmd_df();
    else if(streq(tok[0],"sync")) cmd_sync();
    else if(streq(tok[0],"clear")) cmd_clear();
    else if(streq(tok[0],"pwd")) cmd_pwd();
    else if(streq(tok[0],"cd")) { }
    else if(streq(tok[0],"help")) cmd_help();
    else if(streq(tok[0],"man")) cmd_man();
    else { out_s(tok[0]); out_s(": command not found\r\n"); }
    proc_del_pid(pid);
}

static int tokenize(char*s, char**out, int max){
    int n=0;
    for(;;){
        while(*s==' '||*s=='\t') s++;
        if(!*s) break;
        if(n>=max) break;
        out[n++]=s;
        while(*s && *s!=' ' && *s!='\t') s++;
        if(*s) *s++=0;
    }
    return n;
}

/* -- pipeline runner: '|' pipes into pbuf[], last stage may '>' to a file -- */
#define NPIPE 4
#define PBUF  512
static unsigned char pbuf[NPIPE][PBUF];
static int plen[NPIPE];

static void run_pipeline(char*l){
    char *stages[NPIPE]; int ns=0, i;
    char *gt = fchar(l,'>');
    char *outfile = 0;
    if(gt){ *gt=0; outfile=gt+1; while(*outfile==' '||*outfile=='\t') outfile++; { char*e=outfile; while(*e&&*e!=' '&&*e!='\t') e++; *e=0; } }

    { char *p=l; for(;;){ char*bar=fchar(p,'|'); if(ns<NPIPE){ if(bar)*bar=0; stages[ns++]=p; } if(!bar) break; p=bar+1; } }

    out_fi=-1;
    for(i=0;i<ns;i++){
        if(i==0){ in_bufmode=0; } else { in_bufmode=1; in_buf=pbuf[i-1]; in_pos=0; in_len=plen[i-1]; }
        if(i<ns-1){ out_bufmode=1; out_buf=pbuf[i]; out_len=0; out_cap=PBUF; }
        else if(outfile){
            int fi=fs_find(outfile);
            if(fi<0) fi=fs_create(outfile);
            if(fi<0){ out_bufmode=0; out_s("sh: cannot create "); out_s(outfile); out_s("\r\n"); }
            else { out_bufmode=1; out_buf=fdata[fi]; out_len=0; out_cap=FMAX; out_fi=fi; }
        } else out_bufmode=0;

        tokc=tokenize(stages[i], tok, 16);
        exec_cmd();

        if(i<ns-1) plen[i]=out_len;
        else if(outfile && out_fi>=0){ flen[out_fi]=(short)out_len; }
    }
    in_bufmode=0; out_bufmode=0;
}

static void run_line(char*l){
    for(;;){
        char*semi=fchar(l,';');
        if(semi)*semi=0;
        run_pipeline(l);
        if(!semi) break;
        l=semi+1;
    }
}

/* ---------------- boot / login / shell ---------------- */
static void seed(void){
    fs_seed("readme",
        "MINI-UNIX on the NodeMCU PC.\r\n"
        "This is a real filesystem in RAM.  Try:\r\n"
        "  echo hello > note\r\n"
        "  cat note\r\n"
        "  cat readme | grep real\r\n"
        "  ed note\r\n"
        "  ls ; df ; ps\r\n");
    fs_seed("motd",
        "Welcome to 2.11 BSD mini-UNIX on the NodeMCU PC.\r\n");
    fs_seed("passwd",
        "root::0:0:Operator:/:/bin/sh\r\n");
}

static void banner(void){
    scr_clear();
    cons_out('\r'); cons_out('\n');
    out_s("2.11 BSD mini-UNIX #1: Fri Dec 26 03:14:07 PST 2026\r\n");
    out_s("real mem = 65536 (framebuffer 76800)\r\n");
    out_s("avail mem = 51200\r\n\r\n");
}

static int logged_out;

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
    seed();
    banner();

    nproc=0; nextpid=0;
    proc_add("init", 'I');
    logged_out=0;

    for(;;){
        char buf[64];
        int shpid;
        proc_add("login", 'S');
        out_s("login: ");
        read_line(buf, 40);
        { int i; for(i=0;i<nproc;i++) if(procs[i].pid && streq(procs[i].name,"login")) procs[i].pid=0; }

        out_s("Last login: Fri Dec 26 03:13:52 on tty00\r\n\r\n");
        proc_add("sh", 'R'); shpid=nextpid;

        for(;;){
            out_s("node# ");
            read_line(buf, 64);
            if(streq(buf,"logout")||streq(buf,"exit")){ out_s("logout\r\n"); break; }
            run_line(buf);
        }
        proc_del_pid(shpid);
    }
    return 0;
}
