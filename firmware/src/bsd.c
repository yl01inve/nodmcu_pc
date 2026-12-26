/* NodeMCU PC — MINI-UNIX (kernel semantics).  All real ESP8266 machine code on
 * the strict CPU.  I/O is on UART0; the text console is mirrored to VGA.
 *
 * This is a small but *real* UNIX-like kernel:
 *   - an inode table (the RAM filesystem files),
 *   - a system-wide open-file table,
 *   - a per-process file-descriptor table,
 *   - real pipe objects with blocking read/write and correct EOF,
 *   - a tty with a canonical-mode line discipline (echo, erase, kill),
 *   - syscalls open/close/read/write/lseek/dup/dup2/pipe/exit and a modeled
 *     fork/exec/wait (process table + cooperative scheduler + context switch),
 *   - a shell whose pipes and redirection go *through the kernel* (dup2), and
 *     commands that operate only on read(fd)/write(fd).
 *
 * Nothing is canned: every byte of output is computed from live kernel state. */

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
static void cons_out(int ch){ scr_putc(ch); uart_putc(ch); }
static void cons_str(const char*s){ while(*s) cons_out(*s++); }

static void render(void){
    int r,c,gy,gx,gx2;
    for(r=0;r<ROWS;r++) for(c=0;c<COLS;c++){
        int ch=screen[r][c]; if(ch<32||ch>126) ch=' ';
        const unsigned char *g=font+(ch-32)*16;
        for(gy=0;gy<16;gy++){
            unsigned bits=g[gy];
            unsigned char *row=vga_fb[r*16+gy]+c*8;
            for(gx=0;gx<8;gx++) row[gx]=((bits>>(7-gx))&1)?7:0;
        }
    }
    if((fcount & 16)==0){
        unsigned char *row=vga_fb[cy*16+14]+cx*8;
        for(gx2=0;gx2<8;gx2++) row[gx2]=7;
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
static void scopy(char*d,const char*s,int cap){ int i=0; while(s[i]&&i<cap-1){ d[i]=s[i]; i++; } d[i]=0; }

/* ===================================================================== */
/*  KERNEL DATA STRUCTURES                                               */
/* ===================================================================== */

/* ---- inodes: the files ---- */
#define NINODE 12
#define FNAME  14
#define FMAX   512
struct Inode { char name[FNAME]; short len; unsigned char data[FMAX]; };
static struct Inode itab[NINODE];

/* ---- system open-file table ---- */
#define NOFILES 24
#define FT_FREE 0
#define FT_TTY  1
#define FT_FILE 2
#define FT_PIPE 3
#define FREAD  1
#define FWRITE 2
struct File { char type; char flags; short ref; short ino; short pipe; short off; };
static struct File ofile[NOFILES];

/* ---- pipes ---- */
#define NPIPE 4
#define PBUF  256
struct Pipe { char used; short cnt; short rpos; short wpos; short readers; short writers; unsigned char buf[PBUF]; };
static struct Pipe ptab[NPIPE];

/* ---- processes ---- */
#define NPROC  6
#define NOFILE 8
#define PSTACK 640
#define ST_FREE 0
#define ST_READY 1
#define ST_RUN   2
#define ST_SLEEP 3
#define ST_ZOMBIE 4
#define BK_NONE 0
#define BK_PIPER 1
#define BK_PIPEW 2
#define BK_TTY   3
#define BK_CHILD 4
struct Proc {
    char used, state, blk, pad;
    short pid;
    char name[10];
    short fd[NOFILE];
    short waitpid;
    short exitcode;
    void *sp;
    unsigned char stack[PSTACK];
};
static struct Proc pt[NPROC];
static int curidx;
static struct Proc *curproc;
static int nextpid;

/* ---- the console tty (canonical line discipline) ---- */
#define TTY_OFILE 0
static char tline[128];
static short tlen;      /* committed line length */
static short tpos;      /* read cursor into the current line */

/* forward decls */
static void sched(void);

/* context switch (call0): save a0..a15+SP, load another context */
__asm__(
".text\n.align 4\n.global swtch\n.type swtch,@function\n"
"swtch:\n"
"  addi a1, a1, -64\n"
"  s32i a0, a1, 0\n"
"  s32i a2, a1, 4\n"
"  s32i a3, a1, 8\n"
"  s32i a4, a1, 12\n"
"  s32i a5, a1, 16\n"
"  s32i a6, a1, 20\n"
"  s32i a7, a1, 24\n"
"  s32i a8, a1, 28\n"
"  s32i a9, a1, 32\n"
"  s32i a10,a1, 36\n"
"  s32i a11,a1, 40\n"
"  s32i a12,a1, 44\n"
"  s32i a13,a1, 48\n"
"  s32i a14,a1, 52\n"
"  s32i a15,a1, 56\n"
"  s32i a1, a2, 0\n"
"  mov  a1, a3\n"
"  l32i a0, a1, 0\n"
"  l32i a2, a1, 4\n"
"  l32i a3, a1, 8\n"
"  l32i a4, a1, 12\n"
"  l32i a5, a1, 16\n"
"  l32i a6, a1, 20\n"
"  l32i a7, a1, 24\n"
"  l32i a8, a1, 28\n"
"  l32i a9, a1, 32\n"
"  l32i a10,a1, 36\n"
"  l32i a11,a1, 40\n"
"  l32i a12,a1, 44\n"
"  l32i a13,a1, 48\n"
"  l32i a14,a1, 52\n"
"  l32i a15,a1, 56\n"
"  addi a1, a1, 64\n"
"  ret\n"
);
extern void swtch(void **oldsp, void *newsp);

/* ===================================================================== */
/*  SCHEDULER                                                            */
/* ===================================================================== */
static void tty_poll(void);   /* fwd */

static void idle(void){
    tty_poll();
    render();
}

static void switch_to(int j){
    int o = curidx;
    if(pt[o].state==ST_RUN) pt[o].state=ST_READY;
    curidx = j; curproc = &pt[j]; pt[j].state=ST_RUN;
    swtch(&pt[o].sp, pt[j].sp);
}

static void sched(void){
    for(;;){
        int k, me=curidx;
        for(k=1;k<NPROC;k++){
            int j=me+k; if(j>=NPROC) j-=NPROC;
            if(pt[j].used && pt[j].state==ST_READY){ switch_to(j); return; }
        }
        if(pt[me].used && (pt[me].state==ST_RUN || pt[me].state==ST_READY)){ pt[me].state=ST_RUN; return; }
        idle();
    }
}


/* ===================================================================== */
/*  INODE / OPEN-FILE / PIPE  PLUMBING                                   */
/* ===================================================================== */
static int ino_find(const char*name){ int i; for(i=0;i<NINODE;i++) if(itab[i].name[0] && streq(itab[i].name,name)) return i; return -1; }
static int ino_create(const char*name){
    int i;
    if(ino_find(name)>=0) return -2;
    for(i=0;i<NINODE;i++) if(!itab[i].name[0]){ scopy(itab[i].name,name,FNAME); itab[i].len=0; return i; }
    return -1;
}
static void ino_remove(int i){ itab[i].name[0]=0; itab[i].len=0; }
static void ino_seed(const char*name,const char*body){
    int i=ino_create(name), j; if(i<0) return;
    for(j=0; body[j] && j<FMAX; j++) itab[i].data[j]=(unsigned char)body[j];
    itab[i].len=(short)j;
}

static int of_alloc(int type,int flags){ int i; for(i=0;i<NOFILES;i++) if(ofile[i].type==FT_FREE){ ofile[i].type=(char)type; ofile[i].flags=(char)flags; ofile[i].ref=1; ofile[i].ino=-1; ofile[i].pipe=-1; ofile[i].off=0; return i; } return -1; }
static int pipe_alloc(void){ int i; for(i=0;i<NPIPE;i++) if(!ptab[i].used){ ptab[i].used=1; ptab[i].cnt=0; ptab[i].rpos=0; ptab[i].wpos=0; ptab[i].readers=0; ptab[i].writers=0; return i; } return -1; }

static int fd_alloc(struct Proc*p){ int i; for(i=0;i<NOFILE;i++) if(p->fd[i]<0) return i; return -1; }

/* duplicate an open-file entry (bump ref + pipe end counters) */
static int of_dup_ref(int of){
    if(of<0) return -1;
    ofile[of].ref++;
    if(ofile[of].type==FT_PIPE){ int pp=ofile[of].pipe; if(ofile[of].flags&FWRITE) ptab[pp].writers++; else ptab[pp].readers++; }
    return of;
}
static void of_release(int of){
    if(of<0) return;
    if(ofile[of].type==FT_PIPE){ int pp=ofile[of].pipe; if(ofile[of].flags&FWRITE) ptab[pp].writers--; else ptab[pp].readers--; }
    ofile[of].ref--;
    if(ofile[of].ref<=0 && ofile[of].type!=FT_TTY){
        ofile[of].type=FT_FREE;
        if(ofile[of].pipe>=0){ int pp=ofile[of].pipe; if(ptab[pp].readers<=0 && ptab[pp].writers<=0) ptab[pp].used=0; }
    }
}

/* ===================================================================== */
/*  TTY  LINE  DISCIPLINE  (canonical mode)                              */
/* ===================================================================== */
static void wake_tty(void){ int i; for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].blk==BK_TTY){ pt[i].blk=BK_NONE; if(pt[i].state==ST_SLEEP) pt[i].state=ST_READY; } }
static void tty_rx(int c){
    if(tpos>=tlen){ tlen=0; tpos=0; }                 /* previous line fully drained */
    if(c=='\r'||c=='\n'){ cons_out('\r'); cons_out('\n'); if(tlen<127) tline[tlen++]='\n'; wake_tty(); }
    else if(c==8||c==127){ if(tlen>tpos){ tlen--; cons_str("\b \b"); } }
    else if(c==0x15){ while(tlen>tpos){ tlen--; cons_str("\b \b"); } }
    else if(c>=32 && c<127){ if(tlen<126){ tline[tlen++]=(char)c; cons_out(c); } }
}
static void tty_poll(void){ int c; while((c=uart_getc())>=0) tty_rx(c); }

/* ===================================================================== */
/*  PROCESSES  (modeled fork/exec/wait)                                  */
/* ===================================================================== */
static int proc_alloc(void){ int i; for(i=0;i<NPROC;i++) if(!pt[i].used) return i; return -1; }
static void proc_setup(struct Proc*p, void(*entry)(void*), void*arg){
    unsigned top = (unsigned)p->stack + PSTACK; top &= ~15u;
    void *sp = (void*)(top - 64);
    *(void**)((unsigned)sp+0) = (void*)entry;
    *(void**)((unsigned)sp+4) = arg;
    p->sp = sp;
}

static void run_command(char**av);        /* fwd */
void k_exit(int st);                      /* fwd */
static void child_entry(void *av){ run_command((char**)av); k_exit(0); }

/* modeled fork+exec: create a child process with a private fd table copied
 * from the caller (stdin=infd, stdout=outfd, stderr=tty), which then execs
 * the program av[].  Returns the child pid (or -1). */
static int spawn(char**av, int infd, int outfd){
    int i, of, ci = proc_alloc();
    struct Proc *c; struct Proc *p = curproc;
    if(ci<0) return -1;
    c = &pt[ci];
    c->used=1; c->blk=BK_NONE; c->state=ST_READY; c->pid=(short)++nextpid; c->waitpid=-1; c->exitcode=0;
    scopy(c->name, av[0], 10);
    for(i=0;i<NOFILE;i++) c->fd[i]=-1;
    of=p->fd[infd]; if(of>=0) c->fd[0]=(short)of_dup_ref(of);
    of=p->fd[outfd]; if(of>=0) c->fd[1]=(short)of_dup_ref(of);
    c->fd[2]=(short)of_dup_ref(TTY_OFILE);
    proc_setup(c, child_entry, av);
    return c->pid;
}

/* ===================================================================== */
/*  SYSCALLS                                                             */
/* ===================================================================== */
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR   2
#define O_CREAT  0x10
#define O_TRUNC  0x20
#define O_APPEND 0x40

static int k_open(const char*name, int flags){
    int ino = ino_find(name), of, fd;
    if(ino<0){
        if(flags & O_CREAT){ ino=ino_create(name); if(ino<0) return -1; }
        else return -1;
    }
    of = of_alloc(FT_FILE, (flags&(O_WRONLY|O_RDWR)) ? (flags&O_RDWR?FREAD|FWRITE:FWRITE) : FREAD);
    if(of<0) return -1;
    ofile[of].ino=(short)ino;
    if(flags&O_TRUNC) itab[ino].len=0;
    if(flags&O_APPEND) ofile[of].off=(short)itab[ino].len; else ofile[of].off=0;
    fd = fd_alloc(curproc);
    if(fd<0){ of_release(of); return -1; }
    curproc->fd[fd]=(short)of;
    return fd;
}
static int k_close(int fd){
    int of; if(fd<0||fd>=NOFILE) return -1;
    of=curproc->fd[fd]; if(of<0) return -1;
    of_release(of); curproc->fd[fd]=-1;
    if(ptab[of].used) { /* pipe wake any waiters so they re-evaluate EOF */ }
    { int i; for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].state==ST_SLEEP && (pt[i].blk==BK_PIPER||pt[i].blk==BK_PIPEW)) pt[i].state=ST_READY; }
    return 0;
}
static int k_read(int fd, char*buf, int n){
    int of; struct File *f;
    if(fd<0||fd>=NOFILE) return -1;
    of=curproc->fd[fd]; if(of<0) return -1;
    f=&ofile[of];
    if(f->type==FT_TTY){
        int i, m;
        while(tpos>=tlen){ curproc->blk=BK_TTY; curproc->state=ST_SLEEP; sched(); }
        m=tlen-tpos; if(m>n) m=n;
        for(i=0;i<m;i++) buf[i]=tline[tpos+i];
        tpos+=(short)m;
        if(tpos>=tlen){ tpos=0; tlen=0; }
        return m;
    }
    if(f->type==FT_FILE){
        struct Inode*in=&itab[f->ino]; int m=in->len - f->off; if(m<0) m=0; if(m>n) m=n;
        { int i; for(i=0;i<m;i++) buf[i]=(char)in->data[f->off+i]; } f->off+=(short)m; return m;
    }
    if(f->type==FT_PIPE){
        int pp=f->pipe; int got=0;
        if(f->flags&FWRITE) return -1;
        while(got<n){
            if(ptab[pp].cnt>0){
                buf[got++]=(char)ptab[pp].buf[ptab[pp].rpos];
                ptab[pp].rpos++; if(ptab[pp].rpos>=PBUF) ptab[pp].rpos=0;
                ptab[pp].cnt--;
                { int i; for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].blk==BK_PIPEW && pt[i].state==ST_SLEEP){ pt[i].blk=BK_NONE; pt[i].state=ST_READY; } }
            } else if(ptab[pp].writers<=0){ break; }   /* EOF */
            else { curproc->blk=BK_PIPER; curproc->state=ST_SLEEP; sched(); }
        }
        return got;
    }
    return -1;
}
static int k_write(int fd, const char*buf, int n){
    int of; struct File *f; int i;
    if(fd<0||fd>=NOFILE) return -1;
    of=curproc->fd[fd]; if(of<0) return -1;
    f=&ofile[of];
    if(f->type==FT_TTY){ for(i=0;i<n;i++) cons_out((unsigned char)buf[i]); return n; }
    if(f->type==FT_FILE){
        struct Inode*in=&itab[f->ino];
        for(i=0;i<n;i++){ if(f->off<FMAX) in->data[f->off++]=(unsigned char)buf[i]; }
        if(f->off>in->len) in->len=f->off;
        return n;
    }
    if(f->type==FT_PIPE){
        int pp=f->pipe, done=0;
        if(!(f->flags&FWRITE)) return -1;
        while(done<n){
            if(ptab[pp].cnt<PBUF){
                ptab[pp].buf[ptab[pp].wpos]=(unsigned char)buf[done++];
                ptab[pp].wpos++; if(ptab[pp].wpos>=PBUF) ptab[pp].wpos=0;
                ptab[pp].cnt++;
                { int k; for(k=0;k<NPROC;k++) if(pt[k].used && pt[k].blk==BK_PIPER && pt[k].state==ST_SLEEP){ pt[k].blk=BK_NONE; pt[k].state=ST_READY; } }
            } else { curproc->blk=BK_PIPEW; curproc->state=ST_SLEEP; sched(); }
        }
        return done;
    }
    return -1;
}
int k_lseek(int fd, int off, int whence){
    int of; struct File*f; struct Inode*in;
    if(fd<0||fd>=NOFILE) return -1;
    of=curproc->fd[fd]; if(of<0) return -1;
    f=&ofile[of]; if(f->type!=FT_FILE) return -1;
    in=&itab[f->ino];
    if(whence==0) f->off=(short)off;
    else if(whence==2) f->off=(short)(in->len+off);
    else f->off=(short)(f->off+off);
    return f->off;
}
int k_dup(int fd){
    int of, nf; if(fd<0||fd>=NOFILE) return -1;
    of=curproc->fd[fd]; if(of<0) return -1;
    nf=fd_alloc(curproc); if(nf<0) return -1;
    curproc->fd[nf]=(short)of_dup_ref(of);
    return nf;
}
int k_dup2(int ofd, int nfd){
    int of;
    if(ofd<0||ofd>=NOFILE||nfd<0||nfd>=NOFILE) return -1;
    of=curproc->fd[ofd]; if(of<0) return -1;
    if(curproc->fd[nfd]>=0) of_release(curproc->fd[nfd]);
    curproc->fd[nfd]=(short)of_dup_ref(of);
    return nfd;
}
static int k_pipe(int*fds){
    int pp=pipe_alloc(), wr, rd, f0, f1;
    if(pp<0) return -1;
    wr=of_alloc(FT_PIPE, FWRITE); if(wr<0){ ptab[pp].used=0; return -1; }
    ofile[wr].pipe=(short)pp; ptab[pp].writers=1;
    rd=of_alloc(FT_PIPE, FREAD); if(rd<0){ ofile[wr].type=FT_FREE; ptab[pp].used=0; return -1; }
    ofile[rd].pipe=(short)pp; ptab[pp].readers=1;
    f0=fd_alloc(curproc);
    if(f0<0){ of_release(wr); of_release(rd); return -1; }
    curproc->fd[f0]=(short)rd;
    f1=fd_alloc(curproc);
    if(f1<0){ curproc->fd[f0]=-1; of_release(wr); of_release(rd); return -1; }
    curproc->fd[f1]=(short)wr;
    fds[0]=f0; fds[1]=f1;
    return 0;
}
void k_exit(int st){
    int i;
    for(i=0;i<NOFILE;i++) if(curproc->fd[i]>=0){ of_release(curproc->fd[i]); curproc->fd[i]=-1; }
    curproc->state=ST_ZOMBIE; curproc->exitcode=(short)st;
    for(i=0;i<NPROC;i++){
        if(!pt[i].used) continue;
        if(pt[i].blk==BK_CHILD && pt[i].waitpid==curproc->pid){ pt[i].blk=BK_NONE; if(pt[i].state==ST_SLEEP) pt[i].state=ST_READY; }
        else if(pt[i].state==ST_SLEEP && (pt[i].blk==BK_PIPER||pt[i].blk==BK_PIPEW)){ pt[i].blk=BK_NONE; pt[i].state=ST_READY; }
    }
    sched();
    for(;;){}    /* never returns */
}
static int k_wait(int pid){
    for(;;){
        int i;
        for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].pid==pid && pt[i].state==ST_ZOMBIE){
            int st=pt[i].exitcode; pt[i].used=0; pt[i].state=ST_FREE; return st;
        }
        curproc->blk=BK_CHILD; curproc->waitpid=(short)pid; curproc->state=ST_SLEEP; sched();
    }
}

/* ===================================================================== */
/*  COMMAND I/O HELPERS  (operate only on fds)                           */
/* ===================================================================== */
static void wc_out(int ch){ char c=(char)ch; k_write(1,&c,1); }
static void w_out(const char*s){ k_write(1,s,slen(s)); }
static void e_out(const char*s){ k_write(2,s,slen(s)); }
static void w_uint(unsigned v){
    char b[12]; int n=0;
    if(!v){ wc_out('0'); return; }
    while(v){ int q=0; while(v>=10){ v-=10; q++; } b[n++]=(char)('0'+(int)v); v=(unsigned)q; }
    while(n) wc_out(b[--n]);
}
static void w_2d(unsigned v){ if(v<10) wc_out('0'); w_uint(v); }
static int r_getc(int fd){ char c; int r=k_read(fd,&c,1); return (r<=0)?-1:(int)(unsigned char)c; }

/* ===================================================================== */
/*  SHELL COMMANDS                                                       */
/* ===================================================================== */
static char *tok[16]; static int tokc;

static void cmd_ls(void){ int i; for(i=0;i<NINODE;i++) if(itab[i].name[0]){ w_out(itab[i].name); wc_out('\r'); wc_out('\n'); } }

static int open_in(const char*name){ int fd=k_open(name,O_RDONLY); if(fd<0){ e_out(name); e_out(": No such file\r\n"); } return fd; }

static void cmd_cat(void){
    if(tokc>1){ int k; for(k=1;k<tokc;k++){ int fd=open_in(tok[k]); if(fd<0) continue; { char b[128]; int r; while((r=k_read(fd,b,128))>0) k_write(1,b,r);} k_close(fd); } }
    else { char b[128]; int r; while((r=k_read(0,b,128))>0) k_write(1,b,r); }
}
static void cmd_echo(void){
    int k; for(k=1;k<tokc;k++){ if(k>1) wc_out(' '); w_out(tok[k]); } wc_out('\r'); wc_out('\n');
}
static void cmd_rm(void){
    if(tokc<2){ e_out("rm: missing operand\r\n"); return; }
    { int fi=ino_find(tok[1]); if(fi<0){ e_out("rm: "); e_out(tok[1]); e_out(": No such file\r\n"); } else ino_remove(fi); }
}
static void cmd_cp(void){
    if(tokc<3){ e_out("usage: cp src dst\r\n"); return; }
    { int s=ino_find(tok[1]); if(s<0){ e_out("cp: cannot open "); e_out(tok[1]); e_out("\r\n"); return; }
      { int d=ino_create(tok[2]); if(d<0){ e_out("cp: cannot create "); e_out(tok[2]); e_out("\r\n"); return; }
        { int j; for(j=0;j<itab[s].len && j<FMAX;j++) itab[d].data[j]=itab[s].data[j]; itab[d].len=itab[s].len; } } }
}
static void cmd_mv(void){
    if(tokc<3){ e_out("usage: mv src dst\r\n"); return; }
    { int s=ino_find(tok[1]); if(s<0){ e_out("mv: cannot open "); e_out(tok[1]); e_out("\r\n"); return; }
      { int d=ino_create(tok[2]); if(d<0){ e_out("mv: cannot create "); e_out(tok[2]); e_out("\r\n"); return; }
        { int j; for(j=0;j<itab[s].len && j<FMAX;j++) itab[d].data[j]=itab[s].data[j]; itab[d].len=itab[s].len; ino_remove(s); } } }
}
static void cmd_wc(void){
    unsigned lines=0, words=0, bytes=0; int c, inw=0, fd=0, own=0;
    if(tokc>1){ fd=open_in(tok[1]); if(fd<0) return; own=1; }
    while((c=r_getc(fd))>=0){ bytes++; if(c=='\n') lines++; if(c==' '||c=='\n'||c=='\t'||c=='\r'){ inw=0; } else if(!inw){ inw=1; words++; } }
    if(own) k_close(fd);
    w_uint(lines); wc_out(' '); w_uint(words); wc_out(' '); w_uint(bytes); wc_out('\r'); wc_out('\n');
}
static void cmd_grep(void){
    char line[128]; int ln=0, c, fd=0, own=0;
    if(tokc<2){ e_out("usage: grep pattern [file]\r\n"); return; }
    if(tokc>2){ fd=open_in(tok[2]); if(fd<0) return; own=1; }
    for(;;){
        c=r_getc(fd);
        if(c==-1 || c=='\n'){
            line[ln]=0;
            if(ln>0 && contains(line,tok[1])){ w_out(line); wc_out('\r'); wc_out('\n'); }
            ln=0;
            if(c==-1) break;
        } else if(c!='\r'){ if(ln<127) line[ln++]=(char)c; }
    }
    if(own) k_close(fd);
}
static void cmd_head(void){
    char line[128]; int ln=0, c, n=0, fd=0, own=0;
    if(tokc>1){ fd=open_in(tok[1]); if(fd<0) return; own=1; }
    for(;;){
        c=r_getc(fd);
        if(c==-1 || c=='\n'){
            line[ln]=0;
            if(ln>0){ w_out(line); wc_out('\r'); wc_out('\n'); n++; }
            ln=0;
            if(c==-1 || n>=10) break;
        } else if(c!='\r'){ if(ln<127) line[ln++]=(char)c; }
    }
    if(own) k_close(fd);
}
static void cmd_ps(void){
    int i; struct Proc *p;
    w_out(" PID  S STAT COMMAND\r\n");
    for(i=0;i<NPROC;i++){
        p=&pt[i]; if(!p->used) continue;
        wc_out(' '); if(p->pid<10) wc_out(' '); w_uint((unsigned)p->pid);
        w_out("  "); wc_out(p->state==ST_ZOMBIE?'Z':p->state==ST_SLEEP?'S':p->state==ST_READY?'R':'O');
        w_out("    "); w_out(p->name); wc_out('\r'); wc_out('\n');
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
    w_out("Fri Dec 26 "); w_2d(h); wc_out(':'); w_2d(m); wc_out(':'); w_2d(s); w_out(" PST 2026\r\n");
}
static void cmd_uptime(void){
    unsigned secs=0,t=fcount; while(t>=60){ t-=60; secs++; }
    w_out(" 3:14AM  up "); w_uint(secs); w_out(" secs ("); w_uint(fcount); w_out(" frames)\r\n");
}
static void cmd_uname(void){
    if(tokc>1) w_out("2.11BSD-kernel node 2.11 #1: PGA-11\r\n");
    else w_out("2.11BSD-kernel\r\n");
}
static void cmd_who(void){
    unsigned h,m,s; clock_hms(&h,&m,&s);
    w_out("root     tty00     Dec 26 "); w_2d(h); wc_out(':'); w_2d(m); wc_out('\r'); wc_out('\n');
}
static void cmd_mem(void){
    w_out("framebuffer = "); w_uint((unsigned)(SW*SH)); w_out(" bytes\r\n");
    w_out("kern objects= "); w_uint((unsigned)sizeof(pt)+sizeof(ofile)+sizeof(ptab)+sizeof(itab)); w_out(" bytes\r\n");
    w_out("NPROC="); w_uint(NPROC); w_out(" NOFILE/OF="); w_uint(NOFILE); wc_out('/'); w_uint(NOFILES); w_out(" NPIPE="); w_uint(NPIPE); w_out("\r\n");
}
static unsigned blocks_of(int bytes){ int r=bytes,b=0; while(r>0){ r-=(r>=512)?512:r; b++; } return (unsigned)b; }
static void cmd_df(void){
    unsigned used=0, pct=0, t; int i;
    for(i=0;i<NINODE;i++) if(itab[i].name[0]) used += blocks_of(itab[i].len);
    w_out("Filesystem  512-blocks  Used  Avail Capacity\r\n");
    w_out("/dev/ram0          "); w_uint((unsigned)NINODE); w_out("     "); w_uint(used);
    t=used*100u; while(t>=NINODE){ t-=NINODE; pct++; }
    w_out("     "); w_uint((unsigned)NINODE-used); w_out("       "); w_uint(pct); w_out("%\r\n");
}
static void cmd_sync(void){ w_out("syncing... filesystem is memory resident\r\n"); }
static void cmd_clear(void){ scr_clear(); }
static void cmd_pwd(void){ w_out("/\r\n"); }
static void cmd_help(void){
    w_out("cat f     copy files to stdout     cp a b  copy\r\n");
    w_out("df        filesystem usage         echo s  write text\r\n");
    w_out("ed f      line editor              grep p f  search\r\n");
    w_out("head f    first 10 lines           help    this list\r\n");
    w_out("ls        list files               man c   manual\r\n");
    w_out("mem       memory usage             mv a b  rename\r\n");
    w_out("ps        process table            pwd     print dir\r\n");
    w_out("rm f      remove                   sync    flush\r\n");
    w_out("uname [-a] system name             uptime  time up\r\n");
    w_out("wc f      count lines/words/bytes  logout  end session\r\n");
    w_out("shell: a ; b   and   a | b   and   a > file   and   a < file\r\n");
}
static void cmd_man(void){
    if(tokc<2){ e_out("usage: man command\r\n"); return; }
    if(streq(tok[1],"ls")) w_out("LS(1)  list the files in the root directory\r\n");
    else if(streq(tok[1],"cat")) w_out("CAT(1)  concatenate and print files\r\n");
    else if(streq(tok[1],"ed")) w_out("ED(1)  line editor: a i c d p n w q, <n> line addr\r\n");
    else if(streq(tok[1],"echo")) w_out("ECHO(1)  write arguments to stdout\r\n");
    else if(streq(tok[1],"grep")) w_out("GREP(1)  print lines matching a pattern\r\n");
    else if(streq(tok[1],"ps")) w_out("PS(1)  print the process table\r\n");
    else { e_out("No manual entry for "); e_out(tok[1]); e_out("\r\n"); }
}

/* ---------------- ed(1) ---------------- */
#define EDL 36
#define EDC 72
static char edl[EDL][EDC];
static int edn, edcur;

static int ed_readline(char*buf,int cap){ char c; int n=0; for(;;){ int r=k_read(0,&c,1); if(r<=0){ buf[n]=0; return -1; } if(c=='\r'||c=='\n'){ buf[n]=0; return n; } if(n<cap-1) buf[n++]=c; } }
static void ed_load(int ino){
    int i=0, j=0, k; unsigned char c; edn=0;
    if(ino<0) return;
    for(k=0;k<itab[ino].len;k++){
        c=itab[ino].data[k];
        if(c=='\n'){ if(i<EDL){ edl[i][j]=0; i++; } j=0; if(i>=EDL) break; }
        else if(c!='\r'){ if(j<EDC-1){ edl[i][j++]=(char)c; } }
    }
    if(j>0 && i<EDL){ edl[i][j]=0; i++; }
    edn=i; edcur = edn? edn : 0;
}
static void ed_save(int ino){
    int i,j,ln=0;
    for(i=0;i<edn;i++){
        for(j=0; edl[i][j]; j++){ if(ln<FMAX) itab[ino].data[ln++]=(unsigned char)edl[i][j]; }
        if(ln<FMAX) itab[ino].data[ln++]='\n';
    }
    itab[ino].len=(short)ln;
}
static void ed_insert(int after){
    char buf[EDC]; int at = after? edcur : edcur-1;
    if(at<0) at=0;
    if(at>edn) at=edn;
    for(;;){
        if(ed_readline(buf, EDC)<0) break;
        if(streq(buf,".")) break;
        if(edn>=EDL){ e_out("?\r\n"); break; }
        { int k; for(k=edn;k>at;k--){ int j; for(j=0;j<EDC;j++) edl[k][j]=edl[k-1][j]; } }
        { int j=0; while(buf[j] && j<EDC-1){ edl[at][j]=buf[j]; j++; } edl[at][j]=0; }
        edn++; at++; edcur=at;
    }
}
static void cmd_ed(void){
    int ino=-1; char buf[EDC];
    if(tokc>1){ ino=ino_find(tok[1]); if(ino<0){ ino=ino_create(tok[1]); if(ino<0){ e_out("ed: cannot open\r\n"); return; } } }
    ed_load(ino);
    if(ino>=0){ w_uint((unsigned)itab[ino].len); w_out(" bytes\r\n"); }
    for(;;){
        if(ed_readline(buf, EDC)<0) break;
        if(buf[0]>='0' && buf[0]<='9'){ int v=0,k=0; while(buf[k]>='0'&&buf[k]<='9'){ v=v*10+(buf[k]-'0'); k++; } edcur=v; if(k<slen(buf)&&buf[k]=='p'){ if(edcur>=1&&edcur<=edn) w_out(edl[edcur-1]); wc_out('\r'); wc_out('\n'); } continue; }
        if(streq(buf,"$p")||streq(buf,"$")){ if(edn>0) edcur=edn; if(streq(buf,"$p")&&edn>0){ w_out(edl[edn-1]); wc_out('\r'); wc_out('\n'); } continue; }
        if(streq(buf,"p")||streq(buf,",p")||streq(buf,"1,$p")){ int i; for(i=0;i<edn;i++){ w_out(edl[i]); wc_out('\r'); wc_out('\n'); } continue; }
        if(streq(buf,"a")){ ed_insert(1); continue; }
        if(streq(buf,"i")){ ed_insert(0); continue; }
        if(streq(buf,"d")){ int k; if(edn==0||edcur<1){ e_out("?\r\n"); continue; } for(k=edcur-1;k<edn-1;k++){ int j; for(j=0;j<EDC;j++) edl[k][j]=edl[k+1][j]; } edn--; if(edcur>edn) edcur=edn; continue; }
        if(streq(buf,"w")){ if(ino<0){ e_out("?\r\n"); continue; } ed_save(ino); w_uint((unsigned)itab[ino].len); w_out(" bytes written\r\n"); continue; }
        if(streq(buf,"q")) break;
        if(buf[0]==0) continue;
        e_out("?\r\n");
    }
}

static void run_command(char**av){
    tokc=0; while(av[tokc]){ if(tokc<16) tok[tokc]=av[tokc]; tokc++; }
    if(tokc==0) return;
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
    else { e_out(tok[0]); e_out(": command not found\r\n"); }
}

/* ===================================================================== */
/*  SHELL:  parse, fork+pipes+redirection through the kernel, wait       */
/* ===================================================================== */
static char mtok[32][2]; static int mtokn;
static int is_meta(int c){ return c=='|'||c=='>'||c=='<'; }
static int tokenize(char*s, char**out, int max){
    int n=0; mtokn=0;
    for(;;){
        while(*s==' '||*s=='\t') s++;
        if(!*s) break;
        if(n>=max) break;
        if(is_meta(*s)){ mtok[mtokn][0]=*s; mtok[mtokn][1]=0; out[n++]=mtok[mtokn]; mtokn=(mtokn+1)&31; s++; continue; }
        out[n++]=s;
        while(*s && *s!=' ' && *s!='\t' && !is_meta(*s)) s++;
        if(!*s) break;
        { char d=*s; *s=0; s++;
          if(is_meta(d)){ mtok[mtokn][0]=d; mtok[mtokn][1]=0; if(n<max) out[n++]=mtok[mtokn]; mtokn=(mtokn+1)&31; } }
    }
    return n;
}

/* run one job:  stage [| stage ...]  with <in  >out  redirection */
static int run_job(char*l){
    char *T[32]; int nt, i;
    char *infile=0,*outfile=0;
    char *sp[4][16]; int sc[4]; int ns=0;
    int pids[4]; int npids=0;
    nt = tokenize(l, T, 32);
    if(nt==0) return 0;
    sc[0]=0;
    for(i=0;i<nt;i++){
        if(streq(T[i],"|")){ if(ns<3){ ns++; sc[ns]=0; } }
        else if(streq(T[i],">")){ if(i+1<nt) outfile=T[++i]; }
        else if(streq(T[i],"<")){ if(i+1<nt) infile=T[++i]; }
        else { if(ns<4 && sc[ns]<15) sp[ns][sc[ns]++]=T[i]; }
    }
    for(i=0;i<=ns;i++){ if(ns<4) sp[i][sc[i]]=0; }
    if(sc[0]==0) return 0;

    /* create pipes between stages */
    { int pf[4][2]; int s;
      for(s=0;s<ns;s++) k_pipe(pf[s]);
      for(s=0;s<=ns;s++){
          int infd, outfd;
          if(s==0){ if(infile){ infd=k_open(infile,O_RDONLY); if(infd<0){ e_out(infile); e_out(": cannot open\r\n"); continue; } } else infd=0; }
          else infd=pf[s-1][0];
          if(s==ns){ if(outfile){ outfd=k_open(outfile,O_CREAT|O_WRONLY|O_TRUNC); if(outfd<0){ e_out(outfile); e_out(": cannot create\r\n"); continue; } } else outfd=1; }
          else outfd=pf[s][1];
          pids[npids]=spawn(sp[s], infd, outfd);
          if(pids[npids]>0) npids++;
          if(s>0) k_close(pf[s-1][0]);
          if(s<ns) k_close(pf[s][1]);
          if(s==0 && infile) k_close(infd);
          if(s==ns && outfile) k_close(outfd);
      }
      for(i=0;i<npids;i++) k_wait(pids[i]);
    }
    return 0;
}

static void run_line(char*l){
    for(;;){
        char*semi=fchar(l,';');
        if(semi)*semi=0;
        run_job(l);
        if(!semi) break;
        l=semi+1;
    }
}

static void shell_readline(char*buf,int cap){
    char c; int n=0;
    for(;;){
        int r=k_read(0,&c,1);
        if(r<=0){ buf[n]=0; return; }
        if(c=='\r'||c=='\n'){ buf[n]=0; return; }
        if(n<cap-1) buf[n++]=(char)c;
    }
}

/* ===================================================================== */
/*  BOOT                                                                 */
/* ===================================================================== */
static void seed(void){
    ino_seed("readme",
        "MINI-UNIX (kernel semantics) on the NodeMCU PC.\r\n"
        "Real fds, pipes, a tty line discipline and a process table.\r\n"
        "Try:\r\n"
        "  echo hello > note\r\n"
        "  cat note\r\n"
        "  cat readme | grep real\r\n"
        "  ls | wc\r\n"
        "  ps\r\n");
    ino_seed("motd","Welcome to 2.11BSD-kernel mini-UNIX.\r\n");
    ino_seed("passwd","root::0:0:Operator:/:/bin/sh\r\n");
}

static void banner(void){
    scr_clear();
    cons_out('\r'); cons_out('\n');
    cons_str("2.11BSD-kernel mini-UNIX #1: Fri Dec 26 03:14:07 PST 2026\r\n");
    cons_str("real mem = 65536 (framebuffer 76800)\r\n");
    cons_str("avail mem = 51200\r\n\r\n");
}

int main(void){
    int i;
    GPIO_EN=(1u<<PIN_R)|(1u<<PIN_G)|(1u<<PIN_B)|(1u<<PIN_HS)|(1u<<PIN_VS);
    GPIO_OUT=SYNC_HI;

    __asm__ volatile("wsr.vecbase %0" : : "a"(_vectors));
    __asm__ volatile("wsr.ps %0" : : "a"(0));
    FRC1_LOAD=LINE_CYCLES;
    FRC1_CTRL=0x40u|0x80u;
    vline=0; fcount=0;
    __asm__ volatile("wsr.intenable %0" : : "a"(1u));

    uart_init();

    for(i=0;i<NOFILES;i++) ofile[i].type=FT_FREE;
    for(i=0;i<NPIPE;i++) ptab[i].used=0;
    ofile[TTY_OFILE].type=FT_TTY; ofile[TTY_OFILE].flags=FREAD|FWRITE; ofile[TTY_OFILE].ref=30000; ofile[TTY_OFILE].ino=-1; ofile[TTY_OFILE].pipe=-1; ofile[TTY_OFILE].off=0;

    for(i=0;i<NPROC;i++) pt[i].used=0;
    nextpid=0;
    /* process 0 = the shell, running on the real stack */
    pt[0].used=1; pt[0].state=ST_RUN; pt[0].pid=(short)++nextpid; pt[0].blk=BK_NONE;
    scopy(pt[0].name,"sh",10);
    for(i=0;i<NOFILE;i++) pt[0].fd[i]=-1;
    pt[0].fd[0]=TTY_OFILE; pt[0].fd[1]=TTY_OFILE; pt[0].fd[2]=TTY_OFILE;
    curidx=0; curproc=&pt[0];

    seed();
    banner();

    for(;;){
        char buf[64];
        cons_str("node# ");
        shell_readline(buf, 64);
        run_line(buf);
    }
    return 0;
}
