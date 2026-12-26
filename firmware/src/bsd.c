/* NodeMCU PC — MINI-UNIX (complete minimal Unix).  Real ESP8266 machine code on
 * the strict CPU.  I/O on UART0; the text console is mirrored to VGA.
 *
 * Normative spec: UNIX_DEF.md.  Bytecode program images: UNIX_VM.md.
 * Everything marked MUST there is implemented here and runs on the real CPU:
 *   - hierarchical file system (directories, '/', '.', '..', paths)
 *   - "everything is a file": /dev/tty is a device node
 *   - per-process fd table + system open-file table + inode table
 *   - real fork() (stack + register copy; child returns 0) and exec() that
 *     loads a program image from a file and runs it
 *   - wait() returns child pid + status; getpid()/getppid(); minimal signals + tty ^C
 *   - file metadata + ownership + permissions: stat/fstat, chmod/chown, umask,
 *     enforced r/w/x bits (root bypass); hard links (link, nlink); mknod
 *   - chdir()/getcwd() as kernel calls (the shell's cd/pwd use them)
 *   - a shell whose '>' '<' '|' go through the kernel via dup2
 */
#include "vmprogs.h"
extern const unsigned char font[95 * 16];

/* errno values (per-process; see UNIX_DEF §3.x) */
#define EPERM   1
#define ENOENT  2
#define ESRCH   3
#define EINTR   4
#define EIO     5
#define ENOEXEC 8
#define EBADF   9
#define ECHILD  10
#define EAGAIN  11
#define ENOMEM  12
#define EACCES  13
#define EBUSY   16
#define EEXIST  17
#define ENOTDIR 20
#define EISDIR  21
#define EINVAL  22
#define ENFILE  23
#define EMFILE  24
#define ENOTTY  25
#define ENOSPC  28
#define ESPIPE  29
#define EPIPE   32
#define ENOTEMPTY 39
struct Proc;
static struct Proc *curproc;
static int fail(int e);

/* wait() status encoding: normal exit = (status<<8), signal = signo (low 7 bits) */
#define WIFEXITED(st)   (((st)&0x7f)==0)
#define WEXITSTATUS(st) (((st)>>8)&0xff)
#define WIFSIGNALED(st) (((st)&0x7f)!=0)
#define WTERMSIG(st)    ((st)&0x7f)

/* ---------------- hardware ---------------- */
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

static void ps2_isr_poll(void);
void isr_body(void){
    FRC1_INT = 1;
    ps2_isr_poll(); ps2_isr_poll();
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

/* ---------------- text console ---------------- */
#define COLS 40
#define ROWS 15
static unsigned char screen[ROWS][COLS];
static int cy, cx;
static void scr_clear(void){ int r,c; for(r=0;r<ROWS;r++) for(c=0;c<COLS;c++) screen[r][c]=' '; cy=cx=0; }
static void scr_scroll(void){ int r,c; for(r=0;r<ROWS-1;r++) for(c=0;c<COLS;c++) screen[r][c]=screen[r+1][c]; for(c=0;c<COLS;c++) screen[ROWS-1][c]=' '; cy=ROWS-1; }
static void scr_putc(int ch){
    if(ch=='\r'){ cx=0; } else if(ch=='\n'){ cx=0; cy++; }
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
        for(gy=0;gy<16;gy++){ unsigned bits=g[gy]; unsigned char *row=vga_fb[r*16+gy]+c*8; for(gx=0;gx<8;gx++) row[gx]=((bits>>(7-gx))&1)?7:0; }
    }
    if((fcount & 16)==0){ unsigned char *row=vga_fb[cy*16+14]+cx*8; for(gx2=0;gx2<8;gx2++) row[gx2]=7; }
}

/* ---------------- string helpers ---------------- */
static int slen(const char*s){ int n=0; while(s[n]) n++; return n; }
static int streq(const char*a,const char*b){ while(*a&&*a==*b){a++;b++;} return *a==*b; }
static char* fchar(char*s,int c){ while(*s && *s!=c) s++; return (*s==c)?s:(char*)0; }
static int contains(const char*l,const char*p){ if(!*p) return 1; for(; *l; l++){ const char*a=l,*b=p; while(*a&&*b&&*a==*b){a++;b++;} if(!*b) return 1; } return 0; }
static void scopy(char*d,const char*s,int cap){ int i=0; while(s[i]&&i<cap-1){ d[i]=s[i]; i++; } d[i]=0; }

static int perm_ok(int ino, int want);
/* ===================================================================== */
/*  FILE SYSTEM: inodes, hierarchical directories, devices               */
/* ===================================================================== */
#define NINODE 16
#define MAXNAME 12
#define IDATA 320
#define T_FREE 0
#define T_FILE 1
#define T_DIR  2
#define T_DEV  3
#define DEV_CONSOLE 0
#define DEV_NULL    1
/* st_mode = file type | permission bits (classic octal) */
#define S_IFMT  0170000
#define S_IFREG 0100000
#define S_IFDIR 0040000
#define S_IFCHR 0020000
#define S_IFIFO 0010000
#define S_IRWXU 00700
#define S_IRUSR 00400
#define S_IWUSR 00200
#define S_IXUSR 00100
#define S_IRWXG 00070
#define S_IRWXO 00007
struct Inode { char type; short size; short dev; unsigned short mode; unsigned short uid; unsigned short gid; short nlink; unsigned char data[IDATA]; };
static struct Inode itab[NINODE];
#define DENTSZ 14
static int ino_alloc(int type){
    int i; unsigned short m=(type==T_DIR)?(S_IFDIR|0755):(type==T_DEV)?(S_IFCHR|0666):(S_IFREG|0644);
    for(i=0;i<NINODE;i++) if(itab[i].type==T_FREE){ itab[i].type=(char)type; itab[i].size=0; itab[i].dev=-1; itab[i].mode=m; itab[i].uid=0; itab[i].gid=0; itab[i].nlink=1; return i; }
    return -1;
}
static int dir_nents(int d){ int s=itab[d].size,n=0; while(s>=DENTSZ){ s-=DENTSZ; n++; } return n; }
static char* dir_nth(int d,int n){ return (char*)(itab[d].data + n*DENTSZ); }
static int dir_lookup(int d,const char*name){
    int n=dir_nents(d),i;
    for(i=0;i<n;i++){ char*p=dir_nth(d,i); if(p[0] && streq(p,name)) return *(short*)(p+MAXNAME); }
    return -1;
}
static int dir_add(int d,const char*name,int ino){
    int n=dir_nents(d), i; char*p;
    if(n*DENTSZ+DENTSZ>IDATA) return -1;
    for(i=0;i<n;i++){ char*q=dir_nth(d,i); if(!q[0]){ scopy(q,name,MAXNAME); *(short*)(q+MAXNAME)=(short)ino; if((i+1)*DENTSZ>itab[d].size) itab[d].size=(short)((i+1)*DENTSZ); return 0; } }
    p=dir_nth(d,n); scopy(p,name,MAXNAME); *(short*)(p+MAXNAME)=(short)ino; itab[d].size=(short)((n+1)*DENTSZ); return 0;
}
static int dir_remove(int d,const char*name){
    int n=dir_nents(d),i;
    for(i=0;i<n;i++){ char*p=dir_nth(d,i); if(p[0] && streq(p,name)){ p[0]=0; return 0; } }
    return -1;
}
static void dir_init(int d,int parent){ itab[d].type=T_DIR; itab[d].size=0; dir_add(d,".",d); dir_add(d,"..",parent); }

/* path resolution: returns inode, or -1.  rel=starting dir for relative paths */
static int path_lookup(const char*path,int rel){
    int cur = (path[0]=='/') ? 0 : rel;
    const char*p=path;
    while(*p=='/') p++;
    while(*p){
        char comp[MAXNAME]; int k=0;
        while(*p && *p!='/' && k<MAXNAME-1) comp[k++]=*p++;
        comp[k]=0;
        while(*p=='/') p++;
        if(k==0) continue;
        if(cur<0) return fail(ENOENT);
        if(itab[cur].type!=T_DIR) return fail(ENOTDIR);
        if(!perm_ok(cur,1)) return fail(EACCES);
        cur = dir_lookup(cur, comp);
        if(cur<0) return fail(ENOENT);
    }
    return cur;
}
/* find parent dir + create name there */
static int path_create(const char*path,int type,int rel){
    const char*p=path; int cur=(path[0]=='/')?0:rel; char last[MAXNAME]; int k=0; const char*q;
    while(*p=='/') p++;
    for(;;){
        char comp[MAXNAME]; int m=0;
        while(*p && *p!='/' && m<MAXNAME-1) comp[m++]=*p++;
        comp[m]=0;
        while(*p=='/') p++;
        if(*p==0){ for(k=0;k<MAXNAME-1&&comp[k];k++) last[k]=comp[k]; last[k]=0; break; }
        if(cur<0) return fail(ENOENT);
        if(itab[cur].type!=T_DIR) return fail(ENOTDIR);
        if(!perm_ok(cur,1)) return fail(EACCES);
        { int nx=dir_lookup(cur,comp); if(nx<0) return fail(ENOENT); cur=nx; }
    }
    if(last[0]==0) return fail(EINVAL);
    if(cur<0) return fail(ENOENT);
    if(itab[cur].type!=T_DIR) return fail(ENOTDIR);
    q=last; (void)q;
    { int e=dir_lookup(cur,last); if(e>=0) return e; }
    if(!perm_ok(cur,3)) return fail(EACCES);
    { int ni=ino_alloc(type); if(ni<0) return fail(ENOSPC); if(type==T_DIR) dir_init(ni,cur); if(dir_add(cur,last,ni)<0){ itab[ni].type=T_FREE; return fail(ENOSPC); } return ni; }
}
static int path_unlink(const char*path,int rel){
    const char*p=path; int cur=(path[0]=='/')?0:rel; char last[MAXNAME];
    while(*p=='/') p++;
    for(;;){
        char comp[MAXNAME]; int m=0;
        while(*p && *p!='/' && m<MAXNAME-1) comp[m++]=*p++;
        comp[m]=0;
        while(*p=='/') p++;
        if(*p==0){ int k=0; while(comp[k]&&k<MAXNAME-1){ last[k]=comp[k]; k++; } last[k]=0; break; }
        if(cur<0) return fail(ENOENT);
        if(itab[cur].type!=T_DIR) return fail(ENOTDIR);
        if(!perm_ok(cur,1)) return fail(EACCES);
        { int nx=dir_lookup(cur,comp); if(nx<0) return fail(ENOENT); cur=nx; }
    }
    { int e=dir_lookup(cur,last); if(e<0) return fail(ENOENT); if(e<=0) return fail(EPERM); if(itab[e].type==T_DIR) return fail(EISDIR); if(!perm_ok(cur,3)) return fail(EACCES); dir_remove(cur,last); if(itab[e].nlink>0) itab[e].nlink--; if(itab[e].nlink<=0) itab[e].type=T_FREE; return 0; }
}
/* resolve the parent directory and final component of a path */
static int path_lastdir(const char*path,int rel,int*dout,char*last){
    const char*p=path; int cur=(path[0]=='/')?0:rel, k=0;
    while(*p=='/') p++;
    for(;;){
        char comp[MAXNAME]; int m=0;
        while(*p && *p!='/' && m<MAXNAME-1) comp[m++]=*p++;
        comp[m]=0;
        while(*p=='/') p++;
        if(*p==0){ for(k=0;k<MAXNAME-1&&comp[k];k++) last[k]=comp[k]; last[k]=0; break; }
        if(cur<0) return fail(ENOENT);
        if(itab[cur].type!=T_DIR) return fail(ENOTDIR);
        if(!perm_ok(cur,1)) return fail(EACCES);
        { int nx=dir_lookup(cur,comp); if(nx<0) return fail(ENOENT); cur=nx; }
    }
    if(last[0]==0) return fail(EINVAL);
    if(cur<0) return fail(ENOENT);
    if(itab[cur].type!=T_DIR) return fail(ENOTDIR);
    *dout=cur; return 0;
}
/* hard link: create newname as a second name for the same inode */
static int path_link(const char*oldp,const char*newp,int rel){
    int oi=path_lookup(oldp,rel), d, e; char last[MAXNAME];
    if(oi<0) return -1;
    if(itab[oi].type==T_DIR) return fail(EPERM);
    if(path_lastdir(newp,rel,&d,last)<0) return -1;
    if(!perm_ok(d,3)) return fail(EACCES);
    e=dir_lookup(d,last); if(e>=0) return fail(EEXIST);
    if(dir_add(d,last,oi)<0) return fail(ENOSPC);
    itab[oi].nlink++;
    return 0;
}
/* remove an (empty) directory */
static int path_rmdir(const char*path,int rel){
    int ino=path_lookup(path,rel), d, e, i; char last[MAXNAME];
    if(ino<0) return -1;
    if(ino<=0) return fail(EPERM);
    if(itab[ino].type!=T_DIR) return fail(ENOTDIR);
    { int n=dir_nents(ino); for(i=0;i<n;i++){ char*q=dir_nth(ino,i); if(q[0]&&!streq(q,".")&&!streq(q,"..")) return fail(ENOTEMPTY); } }
    if(path_lastdir(path,rel,&d,last)<0) return -1;
    if(!perm_ok(d,3)) return fail(EACCES);
    e=dir_lookup(d,last); if(e<0) return fail(ENOENT);
    dir_remove(d,last); if(itab[ino].nlink>0) itab[ino].nlink--; if(itab[ino].nlink<=0) itab[ino].type=T_FREE;
    return 0;
}
static int ino_seed_file(const char*path,const char*body){
    int ino=path_create(path,T_FILE,0), j; if(ino<0) return ino;
    for(j=0; body[j] && j<IDATA; j++) itab[ino].data[j]=(unsigned char)body[j];
    itab[ino].size=(short)j; return ino;
}
static int ino_seed_bytes(const char*path,const unsigned char*b,int n){
    int ino=path_create(path,T_FILE,0), j; if(ino<0) return ino;
    for(j=0;j<n && j<IDATA;j++) itab[ino].data[j]=b[j];
    itab[ino].size=(short)j; return ino;
}

/* ===================================================================== */
/*  OPEN FILE TABLE + PIPES                                              */
/* ===================================================================== */
#define NOFILES 24
#define FT_FREE 0
#define FT_TTY  1
#define FT_FILE 2
#define FT_PIPE 3
#define FT_NULL 4
#define FREAD  1
#define FWRITE 2
#define FAPPEND 4
struct File { char type; char flags; short ref; short ino; short pipe; short off; };
static struct File ofile[NOFILES];
#define NPIPE 4
#define PBUF  256
struct Pipe { char used; short cnt; short rpos; short wpos; short readers; short writers; unsigned char buf[PBUF]; };
static struct Pipe ptab[NPIPE];

/* ===================================================================== */
/*  PROCESSES                                                            */
/* ===================================================================== */
#define NPROC  5
#define NOFILE 8
#define PSTACK 768
#define ST_FREE 0
#define ST_READY 1
#define ST_RUN 2
#define ST_SLEEP 3
#define ST_ZOMBIE 4
#define BK_NONE 0
#define BK_PIPER 1
#define BK_PIPEW 2
#define BK_TTY 3
#define BK_CHILD 4
#define BK_INIT 5
#define SIG_DFL 0
#define SIG_IGN 1
#define NSIG   16
#define SIGHUP  1
#define SIGINT  2
#define SIGQUIT 3
#define SIGKILL 9
#define SIGUSR1 10
#define SIGUSR2 12
#define SIGPIPE 13
#define SIGALRM 14
#define SIGTERM 15
struct Proc {
    char used, state, blk, pad;
    short pid;
    short pgid;
    char name[10];
    short fd[NOFILE];
    short cwd;
    short waitpid;
    short exitcode;
    short ppid;
    unsigned short uid, euid, gid, egid, umask;
    char signaled, insig, sigsp, pad2;
    short sigh[NSIG];        /* 0=SIG_DFL, 1=SIG_IGN, >=2 VM handler PC */
    short sigpc;
    unsigned short sigpend;
    short codelen;
    short errno;
    int vstk[48];            /* VM value stack (persists across block/fork) */
    short vmpc;              /* VM program counter */
    unsigned char vmsp;      /* VM value stack pointer */
    signed char vmino;       /* program inode, -1 = native process */
    unsigned char vargc;
    unsigned char pad3;
    char **vargv;            /* shell argv or 0 (use Proc.name as argv[0]) */
    void *sp;
    unsigned stacktop;
    unsigned char vmdata[256];
    unsigned char stack[PSTACK];
};
static struct Proc pt[NPROC];
static int curidx;
static int nextpid;
static short fgpgrp;                     /* foreground process group for ^C */
static void sched(void);
static void k_exit(int st);
int  k_open(const char*, int);
static int perm_ok(int ino, int want);
static int fail(int e){ curproc->errno=(short)e; return -1; }
static void wake_pipe(int pp);

/* context switch */
__asm__(
".section .text\n.literal_position\n.align 4\n.global swtch\n.type swtch,@function\n"
"swtch:\n  addi a1, a1, -64\n"
"  s32i a0, a1, 0\n  s32i a2, a1, 4\n  s32i a3, a1, 8\n  s32i a4, a1, 12\n  s32i a5, a1, 16\n"
"  s32i a6, a1, 20\n  s32i a7, a1, 24\n  s32i a8, a1, 28\n  s32i a9, a1, 32\n  s32i a10,a1, 36\n"
"  s32i a11,a1, 40\n  s32i a12,a1, 44\n  s32i a13,a1, 48\n  s32i a14,a1, 52\n  s32i a15,a1, 56\n"
"  s32i a1, a2, 0\n  mov  a1, a3\n"
"  l32i a0, a1, 0\n  l32i a2, a1, 4\n  l32i a3, a1, 8\n  l32i a4, a1, 12\n  l32i a5, a1, 16\n"
"  l32i a6, a1, 20\n  l32i a7, a1, 24\n  l32i a8, a1, 28\n  l32i a9, a1, 32\n  l32i a10,a1, 36\n"
"  l32i a11,a1, 40\n  l32i a12,a1, 44\n  l32i a13,a1, 48\n  l32i a14,a1, 52\n  l32i a15,a1, 56\n"
"  addi a1, a1, 64\n  ret\n");
extern void swtch(void **oldsp, void *newsp);

/* real fork: capture caller's return addr, SP and callee-saved regs */
__asm__(
".section .text\n.literal_position\n.align 4\n.global sys_fork\n.type sys_fork,@function\n"
"sys_fork:\n  addi a1, a1, -32\n"
"  s32i a0, a1, 0\n  s32i a12, a1, 4\n  s32i a13, a1, 8\n  s32i a14, a1, 12\n  s32i a15, a1, 16\n"
"  l32i a2, a1, 0\n  addi a3, a1, 32\n"
"  l32i a4, a1, 4\n  l32i a5, a1, 8\n  l32i a6, a1, 12\n  l32i a7, a1, 16\n"
"  call0 c_fork\n"
"  l32i a0, a1, 0\n  l32i a12, a1, 4\n  l32i a13, a1, 8\n  l32i a14, a1, 12\n  l32i a15, a1, 16\n"
"  addi a1, a1, 32\n  ret\n");
int sys_fork(void);
static int c_fork(void*ret, unsigned caller_sp, int r12,int r13,int r14,int r15) __attribute__((used));

/* ---- open-file + pipe plumbing ---- */
static int of_alloc(int type,int flags){ int i; for(i=0;i<NOFILES;i++) if(ofile[i].type==FT_FREE){ ofile[i].type=(char)type; ofile[i].flags=(char)flags; ofile[i].ref=1; ofile[i].ino=-1; ofile[i].pipe=-1; ofile[i].off=0; return i; } return -1; }
static int pipe_alloc(void){ int i; for(i=0;i<NPIPE;i++) if(!ptab[i].used){ ptab[i].used=1; ptab[i].cnt=0; ptab[i].rpos=0; ptab[i].wpos=0; ptab[i].readers=0; ptab[i].writers=0; return i; } return -1; }
static int of_dup_ref(int of){ if(of<0) return -1; ofile[of].ref++; if(ofile[of].type==FT_PIPE){ int pp=ofile[of].pipe; if(ofile[of].flags&FWRITE) ptab[pp].writers++; else ptab[pp].readers++; } return of; }
static void of_release(int of){
    if(of<0) return;
    if(ofile[of].type==FT_PIPE){ int pp=ofile[of].pipe; if(ofile[of].flags&FWRITE) ptab[pp].writers--; else ptab[pp].readers--; if(ptab[pp].readers<=0 || ptab[pp].writers<=0) wake_pipe(pp); }
    ofile[of].ref--;
    if(ofile[of].ref<=0 && ofile[of].type!=FT_TTY){
        if(ofile[of].type==FT_PIPE){ int pp=ofile[of].pipe; if(ptab[pp].readers<=0 && ptab[pp].writers<=0) ptab[pp].used=0; }
        ofile[of].type=FT_FREE;
    }
}
static int fd_alloc(struct Proc*p){ int i; for(i=0;i<NOFILE;i++) if(p->fd[i]<0) return i; return -1; }
static void wake_pipe(int pp){ int i; for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].state==ST_SLEEP && (pt[i].blk==BK_PIPER||pt[i].blk==BK_PIPEW)) { pt[i].blk=BK_NONE; pt[i].state=ST_READY; } (void)pp; }

/* ---- tty (canonical line discipline) ---- */
#define TTY_OFILE 0
static char tline[128]; static short tlen, tpos; static int tintr;
static void wake_tty(void){ int i; for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].blk==BK_TTY){ pt[i].blk=BK_NONE; if(pt[i].state==ST_SLEEP) pt[i].state=ST_READY; } }
static void deliver_signal(short pid,int sig);
static int deliver_group(short pgid,int sig);
static void tty_rx(int c){
    if(tpos>=tlen){ tlen=0; tpos=0; }
    if(c=='\r'||c=='\n'){ cons_out('\r'); cons_out('\n'); if(tlen<127) tline[tlen++]='\n'; wake_tty(); }
    else if(c==0x03){ tlen=0; tpos=0; cons_str("^C\r\n"); if(fgpgrp>0) deliver_group(fgpgrp,SIGINT); else { tintr=1; wake_tty(); } }
    else if(c==8||c==127){ if(tlen>tpos){ tlen--; cons_str("\b \b"); } }
    else if(c==0x15){ while(tlen>tpos){ tlen--; cons_str("\b \b"); } }
    else if(c>=32 && c<127){ if(tlen<126){ tline[tlen++]=(char)c; cons_out(c); } }
}
/* ---- PS/2 keyboard (Set-2, scan codes polled from VGA ISR) ---- */
static const char kmap_lo[0x60]={
 [0x0E]='`',[0x15]='q',[0x16]='1',[0x1A]='z',[0x1B]='s',[0x1C]='a',[0x1D]='w',[0x1E]='2',
 [0x21]='c',[0x22]='x',[0x23]='d',[0x24]='e',[0x25]='4',[0x26]='3',[0x29]=' ',[0x2A]='v',
 [0x2B]='f',[0x2C]='t',[0x2D]='r',[0x2E]='5',[0x31]='n',[0x32]='b',[0x33]='h',[0x34]='g',
 [0x35]='y',[0x36]='6',[0x3A]='m',[0x3B]='j',[0x3C]='u',[0x3D]='7',[0x3E]='8',[0x41]=',',
 [0x42]='k',[0x43]='i',[0x44]='o',[0x45]='0',[0x46]='9',[0x49]='.',[0x4A]='/',[0x4B]='l',
 [0x4C]=';',[0x4D]='p',[0x4E]='-',[0x52]='\'',[0x54]='[',[0x55]='=',[0x5B]=']',[0x5D]='\\'
};
static const char kmap_hi[0x60]={
 [0x0E]='~',[0x15]='Q',[0x16]='!',[0x1A]='Z',[0x1B]='S',[0x1C]='A',[0x1D]='W',[0x1E]='@',
 [0x21]='C',[0x22]='X',[0x23]='D',[0x24]='E',[0x25]='$',[0x26]='#',[0x29]=' ',[0x2A]='V',
 [0x2B]='F',[0x2C]='T',[0x2D]='R',[0x2E]='%',[0x31]='N',[0x32]='B',[0x33]='H',[0x34]='G',
 [0x35]='Y',[0x36]='^',[0x3A]='M',[0x3B]='J',[0x3C]='U',[0x3D]='&',[0x3E]='*',[0x41]='<',
 [0x42]='K',[0x43]='I',[0x44]='O',[0x45]=')',[0x46]='(',[0x49]='>',[0x4A]='?',[0x4B]='L',
 [0x4C]=':',[0x4D]='P',[0x4E]='_',[0x52]='"',[0x54]='{',[0x55]='+',[0x5B]='}',[0x5D]='|'
};
static volatile unsigned char ps2q[16];
static volatile unsigned char ps2qh, ps2qt;
static int ps2_state, ps2_bit, ps2_lastclk;
static unsigned char ps2_byte;
static int ps2_shift, ps2_ctrl, ps2_caps, ps2_break, ps2_ext;
static void ps2_put(unsigned char c){
    unsigned char nh=(unsigned char)(ps2qh+1);
    if(nh>=16) nh=0;
    if(nh==ps2qt) return;
    ps2q[ps2qh]=c; ps2qh=nh;
}
static void ps2_decode_byte(unsigned char sc){
    int brk, ext;
    if(sc==0xE0){ ps2_ext=1; return; }
    if(sc==0xF0){ ps2_break=1; return; }
    brk=ps2_break; ext=ps2_ext; ps2_break=0; ps2_ext=0;
    if(!ext && (sc==0x12 || sc==0x59)){ ps2_shift=!brk; return; }
    if(!ext && sc==0x14){ ps2_ctrl=!brk; return; }
    if(!ext && sc==0x58){ if(!brk) ps2_caps=!ps2_caps; return; }
    if(brk || ext) return;
    if(sc==0x5A){ ps2_put('\r'); return; }
    if(sc==0x66){ ps2_put(8); return; }
    if(sc==0x0D){ ps2_put('\t'); return; }
    if(sc>=0x60) return;
    { char c=(ps2_shift?kmap_hi[sc]:kmap_lo[sc]);
      if(!c) return;
      if(c>='a'&&c<='z'){ if(ps2_caps && !ps2_shift) c=(char)(c-32); }
      else if(c>='A'&&c<='Z'){ if(ps2_caps && ps2_shift) c=(char)(c+32); }
      if(ps2_ctrl){
          if(c>='a'&&c<='z') c=(char)(c-'a'+1);
          else if(c>='A'&&c<='Z') c=(char)(c-'A'+1);
      }
      ps2_put((unsigned char)c);
    }
}
static void ps2_isr_poll(void){
    unsigned gp=GPIO_IN;
    int clk=gp&1, data=(gp>>2)&1;
    int fall=(ps2_lastclk==1 && clk==0);
    ps2_lastclk=clk;
    if(!fall) return;
    switch(ps2_state){
      case 0: if(data==0){ ps2_state=1; ps2_bit=0; ps2_byte=0; } break;
      case 1: if(data) ps2_byte|=(unsigned char)(1<<ps2_bit);
              ps2_bit++;
              if(ps2_bit==8) ps2_state=2;
              break;
      case 2: ps2_state=3; break;
      default: { unsigned char b=ps2_byte; ps2_state=0; ps2_decode_byte(b); } break;
    }
}
static void tty_poll(void){
    int c;
    while((c=uart_getc())>=0) tty_rx(c);
    while(ps2qt!=ps2qh){
        int ch=ps2q[ps2qt];
        ps2qt=(unsigned char)(ps2qt+1);
        if(ps2qt>=16) ps2qt=0;
        tty_rx(ch);
    }
}

/* ---- scheduler ---- */
static void idle(void){ tty_poll(); render(); }
static void switch_to(int j){
    int o=curidx;
    if(pt[o].state==ST_RUN) pt[o].state=ST_READY;
    curidx=j; curproc=&pt[j]; pt[j].state=ST_RUN;
    swtch(&pt[o].sp, pt[j].sp);
}
static void sched(void){
    for(;;){
        int k, me=curidx;
        for(k=1;k<NPROC;k++){ int j=me+k; if(j>=NPROC) j-=NPROC; if(pt[j].used && pt[j].state==ST_READY){ switch_to(j); return; } }
        if(pt[me].used && (pt[me].state==ST_RUN || pt[me].state==ST_READY)){ pt[me].state=ST_RUN; return; }
        idle();
    }
}

/* ---- fork / exec / wait / signals ---- */
static int proc_alloc(void){ int i; for(i=0;i<NPROC;i++) if(!pt[i].used) return i; return -1; }
static int c_fork(void*ret, unsigned caller_sp, int r12,int r13,int r14,int r15){
    int ci=proc_alloc(), i; struct Proc*c; struct Proc*p=curproc; unsigned size,cdst,cs; unsigned char*src; unsigned char*dst; unsigned*k; unsigned ctop;
    if(ci<0){ curproc->errno=EAGAIN; return -1; }
    c=&pt[ci];
    c->used=1; c->state=ST_READY; c->blk=BK_NONE; c->pid=(short)++nextpid; c->pgid=p->pgid; c->cwd=p->cwd; c->waitpid=-1; c->exitcode=0; c->signaled=0; c->errno=0;
    c->ppid=p->pid; c->uid=p->uid; c->euid=p->euid; c->gid=p->gid; c->egid=p->egid; c->umask=p->umask;
    c->insig=0; c->sigsp=0; c->sigpc=0; c->sigpend=0; c->codelen=p->codelen;
    c->vmino=-1; c->vmpc=0; c->vmsp=0; c->vargc=0; c->vargv=0;
    for(i=0;i<NSIG;i++) c->sigh[i]=p->sigh[i];
    scopy(c->name,p->name,10);
    for(i=0;i<NOFILE;i++) c->fd[i]=(p->fd[i]>=0)?(short)of_dup_ref(p->fd[i]):-1;
    ctop=((unsigned)c->stack+PSTACK)&~15u; c->stacktop=ctop;
    size=p->stacktop - caller_sp;
    cdst=ctop - size;
    src=(unsigned char*)caller_sp; dst=(unsigned char*)cdst;
    for(i=0;(unsigned)i<size;i++) dst[i]=src[i];
    cs=cdst-64; k=(unsigned*)cs;
    for(i=0;i<16;i++) k[i]=0;
    k[0]=(unsigned)ret;                 /* a0: resume after fork() */
    k[1]=0;                             /* a2: child return value = 0 */
    k[11]=(unsigned)r12; k[12]=(unsigned)r13; k[13]=(unsigned)r14; k[14]=(unsigned)r15; /* a12..a15 */
    c->sp=(void*)cs;
    return c->pid;
}
static int k_wait(int pid,int*status);
static void run_vm(const unsigned char*img,int imglen,char**argv);
static int image_ok(const unsigned char*img,int len){
    int clen,dlen;
    if(len<6) return -1;
    if(img[0]!=0xE1 || img[1]!=0x00) return -1;
    clen=img[2]|(img[3]<<8); dlen=img[4]|(img[5]<<8);
    if(clen<1 || dlen>256) return -1;
    if(6+clen+dlen>len) return -1;
    return 0;
}
static void k_exec(const char*path,char**argv){
    int ino=path_lookup(path,curproc->cwd);
    const char*base=path; const char*q=path; while(*q){ if(*q=='/') base=q+1; q++; }
    if(ino<0 || itab[ino].type!=T_FILE){ curproc->errno=ENOENT; cons_str("exec: "); cons_str(path); cons_str(": not found\r\n"); k_exit(127); }
    scopy(curproc->name,base,10);
    if(!perm_ok(ino,1)){ curproc->errno=EACCES; cons_str(path); cons_str(": permission denied\r\n"); k_exit(126); }
    if(image_ok(itab[ino].data,itab[ino].size)<0){ curproc->errno=ENOEXEC; cons_str("exec: "); cons_str(path); cons_str(": exec format error\r\n"); k_exit(126); }
    { int s; for(s=0;s<NSIG;s++) if(curproc->sigh[s]>SIG_IGN) curproc->sigh[s]=SIG_DFL; } /* caught -> DFL, IGN kept */
    curproc->sigpend=0; curproc->insig=0;
    curproc->vmino=(signed char)ino;
    run_vm(itab[ino].data, itab[ino].size, argv);
    k_exit(1);
}
/* reparent children of a dying process to pid 1 (init) */
static void reparent_orphans(short deadpid){
    int j, woke=0;
    for(j=0;j<NPROC;j++) if(pt[j].used && pt[j].ppid==deadpid && pt[j].pid!=1){ pt[j].ppid=1; woke++; }
    if(woke) for(j=0;j<NPROC;j++) if(pt[j].used && pt[j].blk==BK_INIT){ pt[j].blk=BK_NONE; if(pt[j].state==ST_SLEEP) pt[j].state=ST_READY; }
}
static void wake_exit_waiters(short pid){
    int k;
    for(k=0;k<NPROC;k++){ if(!pt[k].used) continue;
        if(pt[k].blk==BK_CHILD && (pt[k].waitpid==pid || pt[k].waitpid<0)){ pt[k].blk=BK_NONE; if(pt[k].state==ST_SLEEP) pt[k].state=ST_READY; }
        else if(pt[k].state==ST_SLEEP && (pt[k].blk==BK_PIPER||pt[k].blk==BK_PIPEW)){ pt[k].blk=BK_NONE; pt[k].state=ST_READY; } }
}
static void proc_kill_i(int i,int sig){
    int k;
    for(k=0;k<NOFILE;k++) if(pt[i].fd[k]>=0){ of_release(pt[i].fd[k]); pt[i].fd[k]=-1; }
    pt[i].state=ST_ZOMBIE; pt[i].signaled=1; pt[i].exitcode=(short)(sig&0x7f);
    reparent_orphans(pt[i].pid);
    wake_exit_waiters(pt[i].pid);
}
static void signal_proc_i(int i,int sig){
    int act;
    if(sig<=0 || sig>=NSIG) return;
    if(pt[i].pid==1) return;                   /* init ignores signals */
    if(sig==SIGKILL){ proc_kill_i(i,sig); return; }
    act=pt[i].sigh[sig];
    if(act==SIG_IGN) return;
    if(act==SIG_DFL){ proc_kill_i(i,sig); return; }
    pt[i].sigpend |= (unsigned short)(1u<<sig);
    if(pt[i].state==ST_SLEEP){ pt[i].blk=BK_NONE; pt[i].state=ST_READY; }
}
static void deliver_signal(short pid,int sig){
    int i;
    for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].pid==pid) signal_proc_i(i,sig);
}
static int deliver_group(short pgid,int sig){
    int i, n=0;
    for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].pgid==pgid){ signal_proc_i(i,sig); n++; }
    return n;
}
static int k_kill(int pid,int sig){
    int i, n=0;
    if(sig<0 || sig>=NSIG) return fail(EINVAL);
    if(pid>0){ deliver_signal((short)pid,sig); for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].pid==pid) n++; }
    else if(pid==0){ if(sig) signal_proc_i(curidx,sig); n=1; }
    else if(pid==-1){ for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].pid!=1){ if(sig) signal_proc_i(i,sig); n++; } }
    else { n=deliver_group((short)(-pid),sig); }
    return n?0:fail(ESRCH);
}
static int k_signal(int sig,int handler){
    short old;
    if(sig<=0 || sig>=NSIG || sig==SIGKILL) return fail(EINVAL);
    if(handler<0) return fail(EINVAL);
    if(handler>=2 && (curproc->codelen<=0 || handler>=curproc->codelen)) return fail(EINVAL);
    old=curproc->sigh[sig];
    curproc->sigh[sig]=(short)handler;
    return (int)old;
}
static int k_setpgid(int pid,int pgid){
    int i;
    if(pid==0) pid=curproc->pid;
    if(pgid==0) pgid=pid;
    if(pgid<1) return fail(EINVAL);
    for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].pid==pid){ pt[i].pgid=(short)pgid; return 0; }
    return fail(ESRCH);
}
static int k_getpgrp(void){ return curproc->pgid; }
/* called after waking from a blocking syscall: 1 => return EINTR */
static int sig_interrupts(void){
    int s;
    for(s=1;s<NSIG;s++) if(curproc->sigpend & (1u<<s)){
        short act=curproc->sigh[s];
        if(act==SIG_IGN){ curproc->sigpend &= (unsigned short)~(1u<<s); continue; }
        if(s==SIGKILL || act==SIG_DFL){ curproc->sigpend=0; proc_kill_i(curidx,s); sched(); for(;;){} }
        if(!curproc->insig) return 1;
    }
    return 0;
}
/* before executing user code: return handler PC (0 = none) */
static int take_signal(int clen){
    int s;
    for(s=1;s<NSIG;s++) if(curproc->sigpend & (1u<<s)){
        short act=curproc->sigh[s];
        if(act==SIG_IGN){ curproc->sigpend &= (unsigned short)~(1u<<s); continue; }
        if(s==SIGKILL || act==SIG_DFL || act<2 || act>=clen){ curproc->sigpend=0; proc_kill_i(curidx,s); sched(); for(;;){} }
        if(curproc->insig) return 0;
        curproc->sigpend &= (unsigned short)~(1u<<s);
        return act;
    }
    return 0;
}
static int k_wait(int pid,int*status){
    for(;;){
        int i, child=0;
        for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].ppid==curproc->pid && (pid<0 || pt[i].pid==pid) && pt[i].state==ST_ZOMBIE){
            int st=pt[i].exitcode, who=pt[i].pid; pt[i].used=0; pt[i].state=ST_FREE; if(status)*status=st; return who;
        }
        for(i=0;i<NPROC;i++) if(pt[i].used && pt[i].ppid==curproc->pid && (pid<0 || pt[i].pid==pid)){ child=1; break; }
        if(!child) return fail(ECHILD);
        curproc->blk=BK_CHILD; curproc->waitpid=(short)pid; curproc->state=ST_SLEEP; sched();
        if(sig_interrupts()) return fail(EINTR);
    }
}
static void init_main(void){ int st; for(;;){ while(k_wait(-1,&st)<0){ curproc->blk=BK_INIT; curproc->state=ST_SLEEP; sched(); } } }

/* ===================================================================== */
/*  FILE METADATA / OWNERSHIP / PERMISSION SYSCALLS                      */
/* ===================================================================== */
struct kstat { unsigned short mode, uid, gid, nlink; short size, dev; };
/* want: bit0 = execute, bit1 = write, bit2 = read  (owner/group/other, root bypass) */
static int perm_ok(int ino,int want){
    unsigned short m; int bits;
    if(ino<0) return 0;
    if(curproc->euid==0) return 1;
    m=itab[ino].mode;
    if(curproc->euid==itab[ino].uid) bits=(m>>6)&7;
    else if(curproc->egid==itab[ino].gid) bits=(m>>3)&7;
    else bits=m&7;
    return (bits&want)==want;
}
static int fill_stat(int ino,struct kstat*st){
    if(ino<0) return -1;
    st->mode=itab[ino].mode; st->uid=itab[ino].uid; st->gid=itab[ino].gid;
    st->nlink=(unsigned short)itab[ino].nlink; st->size=itab[ino].size; st->dev=itab[ino].dev;
    return 0;
}
static int k_stat(const char*path,struct kstat*st){ return fill_stat(path_lookup(path,curproc->cwd),st); }
static int k_fstat(int fd,struct kstat*st){
    int of; struct File*f;
    if(fd<0||fd>=NOFILE) return fail(EBADF);
    of=curproc->fd[fd]; if(of<0) return fail(EBADF);
    f=&ofile[of];
    if(f->type==FT_FILE) return fill_stat(f->ino,st);
    if(f->type==FT_PIPE){ int pp=f->pipe;
        st->mode=(unsigned short)(S_IFIFO|0600); st->uid=curproc->euid; st->gid=curproc->egid;
        st->nlink=1; st->size=ptab[pp].cnt; st->dev=0; return 0; }
    if(f->type==FT_TTY || f->type==FT_NULL){
        if(f->ino>=0) return fill_stat(f->ino,st);
        st->mode=(unsigned short)(S_IFCHR|0666); st->uid=0; st->gid=0; st->nlink=1; st->size=0;
        st->dev=(f->type==FT_NULL)?DEV_NULL:DEV_CONSOLE; return 0; }
    return fail(EBADF);
}
static int k_access(const char*path,int mode){ int ino=path_lookup(path,curproc->cwd); if(ino<0) return -1; if(!perm_ok(ino,mode&7)) return fail(EACCES); return 0; }
static int k_chmod(const char*path,unsigned short mode){
    int ino=path_lookup(path,curproc->cwd); if(ino<0) return -1;
    if(curproc->euid!=0 && itab[ino].uid!=curproc->euid) return fail(EPERM);
    itab[ino].mode=(unsigned short)((itab[ino].mode&S_IFMT)|(mode&07777)); return 0;
}
static int k_chown(const char*path,int uid,int gid){
    int ino=path_lookup(path,curproc->cwd); if(ino<0) return -1;
    if(curproc->euid!=0) return fail(EPERM);
    if(uid>=0) itab[ino].uid=(unsigned short)uid;
    if(gid>=0) itab[ino].gid=(unsigned short)gid;
    return 0;
}
static int k_seteuid(int uid){
    if(uid<0) return fail(EINVAL);
    if(curproc->euid==0 || uid==curproc->uid || uid==curproc->euid){ curproc->euid=(unsigned short)uid; return 0; }
    return fail(EPERM);
}
static int k_setuid(int uid){
    if(uid<0) return fail(EINVAL);
    if(curproc->euid==0){ curproc->uid=curproc->euid=(unsigned short)uid; return 0; }
    if(uid==curproc->uid || uid==curproc->euid){ curproc->euid=(unsigned short)uid; return 0; }
    return fail(EPERM);
}
static int k_rename(const char*oldp,const char*newp){
    int oi=path_lookup(oldp,curproc->cwd), od, nd, e; char ol[MAXNAME], nl[MAXNAME];
    if(oi<0) return -1;
    if(oi<=0) return fail(EPERM);
    if(path_lastdir(oldp,curproc->cwd,&od,ol)<0) return -1;
    if(path_lastdir(newp,curproc->cwd,&nd,nl)<0) return -1;
    if(!perm_ok(od,3) || !perm_ok(nd,3)) return fail(EACCES);
    if(itab[oi].type==T_DIR){
        int x=nd;
        while(x>0){ if(x==oi) return fail(EINVAL); x=dir_lookup(x,".."); }
    }
    e=dir_lookup(nd,nl);
    if(e==oi) return 0;
    if(e>=0){
        if(itab[e].type==T_DIR){
            int n=dir_nents(e),i;
            if(itab[oi].type!=T_DIR) return fail(EISDIR);
            for(i=0;i<n;i++){ char*q=dir_nth(e,i); if(q[0]&&!streq(q,".")&&!streq(q,"..")) return fail(ENOTEMPTY); }
        } else if(itab[oi].type==T_DIR) return fail(ENOTDIR);
        dir_remove(nd,nl);
        if(itab[e].nlink>0) itab[e].nlink--;
        if(itab[e].nlink<=0) itab[e].type=T_FREE;
    }
    dir_remove(od,ol);
    if(dir_add(nd,nl,oi)<0){ dir_add(od,ol,oi); return fail(ENOSPC); }
    if(itab[oi].type==T_DIR){
        int n=dir_nents(oi),i;
        for(i=0;i<n;i++){ char*q=dir_nth(oi,i); if(streq(q,"..")){ *(short*)(q+MAXNAME)=(short)nd; break; } }
    }
    return 0;
}
static int k_chdir(const char*path){
    int ino=path_lookup(path,curproc->cwd);
    if(ino<0) return -1;
    if(itab[ino].type!=T_DIR) return fail(ENOTDIR);
    if(!perm_ok(ino,1)) return fail(EACCES);
    curproc->cwd=(short)ino; return 0;
}
static int k_getppid(void){ return curproc->ppid; }
static int k_umask(int m){ int old=(int)curproc->umask; curproc->umask=(unsigned short)(m&0777); return old; }
static int k_mknod(const char*path,unsigned short mode,short dev){
    int ino, d; char last[MAXNAME];
    if(curproc->euid!=0) return fail(EPERM);
    if(path_lastdir(path,curproc->cwd,&d,last)<0) return -1;
    if(dir_lookup(d,last)>=0) return fail(EEXIST);
    ino=path_create(path,T_DEV,curproc->cwd); if(ino<0) return -1;
    itab[ino].type=T_DEV; itab[ino].mode=(unsigned short)(S_IFCHR|(mode&07777)); itab[ino].dev=dev; itab[ino].nlink=1;
    return 0;
}
static int k_rmdir(const char*path){ return path_rmdir(path,curproc->cwd); }
static int k_getcwd(char*buf,int cap){
    int path[16]; int n=0, cur=curproc->cwd, i, p=0;
    if(cap<2) return -1;
    while(n<16){ path[n++]=cur; if(cur==0) break; cur=dir_lookup(cur,".."); if(cur<0) break; }
    buf[p++]='/';
    for(i=n-1;i>=1;i--){
        int d=path[i], child=path[i-1], cnt=dir_nents(d), j; const char*nm="";
        for(j=0;j<cnt;j++){ char*q=dir_nth(d,j); if(q[0]&&*(short*)(q+MAXNAME)==child){ nm=q; break; } }
        { int L=0; while(nm[L]&&L<MAXNAME){ if(p<cap-2) buf[p++]=nm[L]; L++; } }
        if(i>1){ if(p<cap-1) buf[p++]='/'; }
    }
    buf[p]=0; return p;
}

/* ===================================================================== */
/*  SYSTEM CALLS                                                         */
/* ===================================================================== */
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR   2
#define O_CREAT  0x10
#define O_TRUNC  0x20
#define O_APPEND 0x40
int k_open(const char*name,int flags){
    int ino, of, fd, acc, want;
    ino = path_lookup(name, curproc->cwd);
    if(ino<0){
        if(flags&O_CREAT){
            ino=path_create(name,T_FILE,curproc->cwd); if(ino<0) return -1;
            itab[ino].mode=(unsigned short)(S_IFREG|(0777&(~curproc->umask)));
            itab[ino].uid=curproc->euid; itab[ino].gid=curproc->egid;
        }
        else return -1;
    }
    if(itab[ino].type==T_DEV){
        of=of_alloc(itab[ino].dev==DEV_NULL?FT_NULL:FT_TTY,FREAD|FWRITE);
        if(of<0) return fail(ENFILE);
        ofile[of].ino=(short)ino;
    }
    else {
        if(itab[ino].type!=T_FILE) return fail(itab[ino].type==T_DIR?EISDIR:EACCES);
        acc=(flags&O_RDWR)?(FREAD|FWRITE):(flags&O_WRONLY)?FWRITE:FREAD;
        want=((acc&FREAD)?4:0)|((acc&FWRITE)?2:0);
        if(!perm_ok(ino,want)) return fail(EACCES);
        of=of_alloc(FT_FILE,acc|((flags&O_APPEND)?FAPPEND:0));
        if(of<0) return fail(ENFILE);
        ofile[of].ino=(short)ino;
        if(flags&O_TRUNC) itab[ino].size=0;
        ofile[of].off=(flags&O_APPEND)?itab[ino].size:0;
    }
    fd=fd_alloc(curproc); if(fd<0){ of_release(of); return fail(EMFILE); }
    curproc->fd[fd]=(short)of; return fd;
}
int k_creat(const char*name){ return k_open(name,O_WRONLY|O_CREAT|O_TRUNC); }
int k_close(int fd){
    int of, pp; if(fd<0||fd>=NOFILE) return fail(EBADF);
    of=curproc->fd[fd]; if(of<0) return fail(EBADF);
    pp=ofile[of].pipe;
    of_release(of); curproc->fd[fd]=-1;
    if(pp>=0) wake_pipe(pp);
    return 0;
}
int k_read(int fd,char*buf,int n){
    int of; struct File*f;
    if(fd<0||fd>=NOFILE) return fail(EBADF);
    of=curproc->fd[fd]; if(of<0) return fail(EBADF);
    f=&ofile[of];
    if(n<=0) return 0;
    if(f->type==FT_TTY){ int i,m; while(tpos>=tlen){ if(tintr){ tintr=0; tlen=0; tpos=0; return fail(EINTR); } curproc->blk=BK_TTY; curproc->state=ST_SLEEP; sched(); if(sig_interrupts()) return fail(EINTR); } m=tlen-tpos; if(m>n) m=n; for(i=0;i<m;i++) buf[i]=tline[tpos+i]; tpos+=(short)m; if(tpos>=tlen){tpos=0;tlen=0;} return m; }
    if(f->type==FT_NULL) return 0;
    if(f->type==FT_FILE){ struct Inode*in=&itab[f->ino]; int m; if(!(f->flags&FREAD)) return fail(EBADF); m=in->size - f->off; if(m<0) m=0; if(m>n) m=n; { int i; for(i=0;i<m;i++) buf[i]=(char)in->data[f->off+i]; } f->off+=(short)m; return m; }
    if(f->type==FT_PIPE){ int pp=f->pipe, got=0, m; if(!(f->flags&FREAD)) return fail(EBADF);
        for(;;){
            if(ptab[pp].cnt>0){
                m=ptab[pp].cnt; if(m>n) m=n;
                while(m>0){ buf[got++]=(char)ptab[pp].buf[ptab[pp].rpos]; ptab[pp].rpos++; if(ptab[pp].rpos>=PBUF) ptab[pp].rpos=0; ptab[pp].cnt--; m--; }
                wake_pipe(pp);
                return got;
            }
            if(ptab[pp].writers<=0) return 0;
            curproc->blk=BK_PIPER; curproc->state=ST_SLEEP; sched();
            if(sig_interrupts()) return fail(EINTR);
        }
    }
    return fail(EBADF);
}
int k_write(int fd,const char*buf,int n){
    int of; struct File*f; int i;
    if(fd<0||fd>=NOFILE) return fail(EBADF);
    of=curproc->fd[fd]; if(of<0) return fail(EBADF);
    f=&ofile[of];
    if(n<=0) return 0;
    if(f->type==FT_TTY){ for(i=0;i<n;i++) cons_out((unsigned char)buf[i]); return n; }
    if(f->type==FT_NULL) return n;
    if(f->type==FT_FILE){ struct Inode*in=&itab[f->ino]; if(!(f->flags&FWRITE)) return fail(EBADF); if(f->flags&FAPPEND) f->off=in->size; for(i=0;i<n;i++){ if(f->off<IDATA) in->data[f->off++]=(unsigned char)buf[i]; } if(f->off>in->size) in->size=f->off; return n; }
    if(f->type==FT_PIPE){ int pp=f->pipe, done=0; if(!(f->flags&FWRITE)) return fail(EBADF);
        for(;;){
            if(ptab[pp].readers<=0){
                curproc->errno=EPIPE;
                deliver_signal(curproc->pid,SIGPIPE);
                if(curproc->state==ST_ZOMBIE){ sched(); for(;;){} }
                return -1;
            }
            if(done>=n) return done;
            if(ptab[pp].cnt<PBUF){ ptab[pp].buf[ptab[pp].wpos]=(unsigned char)buf[done++]; ptab[pp].wpos++; if(ptab[pp].wpos>=PBUF) ptab[pp].wpos=0; ptab[pp].cnt++; wake_pipe(pp); }
            else { curproc->blk=BK_PIPEW; curproc->state=ST_SLEEP; sched(); if(sig_interrupts()) return fail(EINTR); }
        }
    }
    return fail(EBADF);
}
int k_lseek(int fd,int off,int whence){
    int of; struct File*f;
    if(fd<0||fd>=NOFILE) return fail(EBADF);
    of=curproc->fd[fd]; if(of<0) return fail(EBADF);
    f=&ofile[of];
    if(f->type!=FT_FILE) return fail(ESPIPE);
    if(whence==0) f->off=(short)off;
    else if(whence==2) f->off=(short)(itab[f->ino].size+off);
    else if(whence==1) f->off=(short)(f->off+off);
    else return fail(EINVAL);
    return f->off;
}
int k_dup(int fd){ int of,nf; if(fd<0||fd>=NOFILE) return fail(EBADF); of=curproc->fd[fd]; if(of<0) return fail(EBADF); nf=fd_alloc(curproc); if(nf<0) return fail(EMFILE); curproc->fd[nf]=(short)of_dup_ref(of); return nf; }
int k_dup2(int ofd,int nfd){ int of; if(ofd<0||ofd>=NOFILE||nfd<0||nfd>=NOFILE) return fail(EBADF); of=curproc->fd[ofd]; if(of<0) return fail(EBADF); if(ofd==nfd) return nfd; if(curproc->fd[nfd]>=0) of_release(curproc->fd[nfd]); curproc->fd[nfd]=(short)of_dup_ref(of); return nfd; }
static int k_pipe(int*fds){ int pp=pipe_alloc(), wr, rd, f0, f1; if(pp<0) return fail(ENFILE); wr=of_alloc(FT_PIPE,FWRITE); if(wr<0){ ptab[pp].used=0; return fail(ENFILE); } ofile[wr].pipe=(short)pp; ptab[pp].writers=1; rd=of_alloc(FT_PIPE,FREAD); if(rd<0){ ofile[wr].type=FT_FREE; ptab[pp].used=0; return fail(ENFILE); } ofile[rd].pipe=(short)pp; ptab[pp].readers=1; f0=fd_alloc(curproc); if(f0<0){ of_release(wr); of_release(rd); return fail(EMFILE); } curproc->fd[f0]=(short)rd; f1=fd_alloc(curproc); if(f1<0){ curproc->fd[f0]=-1; of_release(wr); of_release(rd); return fail(EMFILE); } curproc->fd[f1]=(short)wr; fds[0]=f0; fds[1]=f1; return 0; }
static void k_exit(int st){
    int i;
    for(i=0;i<NOFILE;i++) if(curproc->fd[i]>=0){ of_release(curproc->fd[i]); curproc->fd[i]=-1; }
    curproc->state=ST_ZOMBIE; curproc->exitcode=(short)((st&0xff)<<8); curproc->signaled=0;
    reparent_orphans(curproc->pid);
    wake_exit_waiters(curproc->pid);
    sched();
    for(;;){}
}

/* ===================================================================== */
/*  BYTECODE VM (runs an exec'd program image)                           */
/* ===================================================================== */
static void vm_exit(int s){ k_exit(s); }
static void vm_putstat(unsigned char*data,int dst,const struct kstat*k){
    unsigned v[6]; int n;
    v[0]=k->mode; v[1]=(unsigned short)k->size; v[2]=(unsigned short)k->dev; v[3]=k->uid; v[4]=k->gid; v[5]=k->nlink;
    for(n=0;n<6;n++){ data[(dst+2*n)&255]=(unsigned char)(v[n]&255); data[(dst+2*n+1)&255]=(unsigned char)((v[n]>>8)&255); }
}
static void vm_loop(const unsigned char*code);
static void vm_entry(void){
    int v=curproc->vmino;
    if(v<0) vm_exit(1);
    vm_loop(itab[v].data+6);
}
static int k_fork_vm(int pc,int sp){
    int ci, i; struct Proc*c, *p=curproc; unsigned top; unsigned *fr;
    if(sp<0 || sp>=47) return fail(EAGAIN);
    ci=proc_alloc();
    if(ci<0) return fail(EAGAIN);
    c=&pt[ci];
    c->used=1; c->state=ST_READY; c->blk=BK_NONE; c->pid=(short)++nextpid; c->pgid=p->pgid; c->cwd=p->cwd;
    c->waitpid=-1; c->exitcode=0; c->signaled=0; c->errno=0;
    c->ppid=p->pid; c->uid=p->uid; c->euid=p->euid; c->gid=p->gid; c->egid=p->egid; c->umask=p->umask;
    c->insig=p->insig; c->sigsp=p->sigsp; c->sigpc=p->sigpc; c->sigpend=0;
    c->codelen=p->codelen; c->vmino=p->vmino; c->vmpc=(short)pc; c->vargc=p->vargc; c->vargv=p->vargv;
    for(i=0;i<NSIG;i++) c->sigh[i]=p->sigh[i];
    scopy(c->name,p->name,10);
    for(i=0;i<NOFILE;i++) c->fd[i]=(p->fd[i]>=0)?(short)of_dup_ref(p->fd[i]):-1;
    for(i=0;i<256;i++) c->vmdata[i]=p->vmdata[i];
    for(i=0;i<48;i++) c->vstk[i]=p->vstk[i];
    c->vstk[sp]=0;                     /* child returns 0 from fork */
    c->vmsp=(unsigned char)(sp+1);
    c->stacktop=((unsigned)c->stack+PSTACK)&~15u;
    top=c->stacktop-64; fr=(unsigned*)top;
    for(i=0;i<16;i++) fr[i]=0;
    fr[0]=(unsigned)vm_entry;          /* fresh native frame resumes VM state */
    c->sp=(void*)fr;
    return c->pid;
}
static void run_vm(const unsigned char*img,int imglen,char**argv){
    int clen=img[2]|(img[3]<<8); int dlen=img[4]|(img[5]<<8);
    unsigned char *data=curproc->vmdata;
    int i, argc=0;
    (void)imglen;
    curproc->codelen=(short)clen;
    curproc->vmpc=0; curproc->vmsp=0;
    for(i=0;i<256;i++) data[i]=0;
    for(i=0;i<dlen && i<256;i++) data[i]=img[6+clen+i];
    while(argv && argv[argc] && argc<255) argc++;
    curproc->vargv=argv; curproc->vargc=(unsigned char)argc;
    vm_loop(img+6);
}
static void vm_loop(const unsigned char*code){
    int clen=curproc->codelen;
    unsigned char *data=curproc->vmdata;
    int *stk=curproc->vstk;
    int sp=curproc->vmsp; int pc=curproc->vmpc;
    int i;
    for(;;){
        int op;
        if(pc<0||pc>=clen) vm_exit(1);
        { int h=take_signal(clen); if(h){ curproc->sigpc=(short)pc; curproc->sigsp=(unsigned char)sp; curproc->insig=1; pc=h; continue; } }
        op=code[pc++];
        if(op==0x00) vm_exit(0);
        else if(op==0x01) stk[sp++]=code[pc++];
        else if(op==0x02) sp--;
        else if(op==0x03){ stk[sp]=stk[sp-1]; sp++; }
        else if(op==0x04){ int t=stk[sp-1]; stk[sp-1]=stk[sp-2]; stk[sp-2]=t; }
        else if(op==0x05){ stk[sp]=stk[sp-2]; sp++; }
        else if(op==0x06){ int b=stk[--sp],a=stk[--sp]; stk[sp++]=a+b; }
        else if(op==0x07){ int b=stk[--sp],a=stk[--sp]; stk[sp++]=a-b; }
        else if(op==0x08){ int b=stk[--sp],a=stk[--sp]; stk[sp++]=(a<b)?1:0; }
        else if(op==0x09){ int b=stk[--sp],a=stk[--sp]; stk[sp++]=(a==b)?1:0; }
        else if(op==0x0A){ int a=stk[--sp]; stk[sp++]=data[a&255]; }
        else if(op==0x0B){ int ad=stk[--sp],v=stk[--sp]; data[ad&255]=(unsigned char)v; }
        else if(op==0x0C){ short r=(short)(code[pc]|(code[pc+1]<<8)); pc+=2; pc+=r; }
        else if(op==0x0D){ short r=(short)(code[pc]|(code[pc+1]<<8)); pc+=2; if(stk[--sp]==0) pc+=r; }
        else if(op==0x0E){ short r=(short)(code[pc]|(code[pc+1]<<8)); pc+=2; if(stk[--sp]!=0) pc+=r; }
        else if(op==0x0F){
            int s=code[pc++];
            if(s==0){ int st=stk[--sp]; vm_exit(st); }
            else if(s==1){ int ln=stk[--sp],ad=stk[--sp],fd=stk[--sp]; stk[sp++]=k_write(fd,(char*)data+(ad&255),ln); }
            else if(s==2){ int ln=stk[--sp],ad=stk[--sp],fd=stk[--sp]; stk[sp++]=k_read(fd,(char*)data+(ad&255),ln); }
            else if(s==3){ int fl=stk[--sp],ad=stk[--sp]; stk[sp++]=k_open((char*)data+(ad&255),fl); }
            else if(s==4){ int fd=stk[--sp]; stk[sp++]=k_close(fd); }
            else if(s==5) stk[sp++]=curproc->vargc;
            else if(s==6){ int dst=stk[--sp],ii=stk[--sp]; const char*sv="";
                if(ii>=0 && ii<curproc->vargc){ if(curproc->vargv) sv=curproc->vargv[ii]; else if(ii==0) sv=curproc->name; }
                int L=slen(sv); if(L>64) L=64; for(i=0;i<L;i++) data[(dst+i)&255]=sv[i]; stk[sp++]=L; }
            else if(s==7){ int dst=stk[--sp],ii=stk[--sp]; int n=dir_nents(curproc->cwd); int seen=0,f=0; int name=-1;
                for(f=0;f<n && name<0;f++){ char*p=dir_nth(curproc->cwd,f); if(!p[0]||streq(p,".")||streq(p,"..")) continue; if(seen==ii) name=f; seen++; }
                if(name>=0){ char*p=dir_nth(curproc->cwd,name); int L=0; while(p[L]&&L<MAXNAME){ data[(dst+L)&255]=(unsigned char)p[L]; L++; } stk[sp++]=L; } else stk[sp++]=0; }
            else if(s==8) stk[sp++]=curproc->pid;
            else if(s==9){ int dst=stk[--sp],ad=stk[--sp]; struct kstat kst;
                if(k_stat((char*)data+(ad&255),&kst)<0) stk[sp++]=-1; else { vm_putstat(data,dst,&kst); stk[sp++]=0; } }
            else if(s==10){ int ad=stk[--sp]; stk[sp++]=k_chdir((char*)data+(ad&255)); }
            else if(s==11) stk[sp++]=k_getppid();
            else if(s==12){ int dst=stk[--sp]; stk[sp++]=k_getcwd((char*)data+(dst&255),64); }
            else if(s==13){ int dst=stk[--sp],fd=stk[--sp]; struct kstat kst;
                if(k_fstat(fd,&kst)<0) stk[sp++]=-1; else { vm_putstat(data,dst,&kst); stk[sp++]=0; } }
            else if(s==14){ int mode=stk[--sp],ad=stk[--sp]; stk[sp++]=k_access((char*)data+(ad&255),mode); }
            else if(s==15) stk[sp++]=curproc->errno;
            else if(s==16){ int sig=stk[--sp],pid=stk[--sp]; stk[sp++]=k_kill(pid,sig); }
            else if(s==17){ int h=stk[--sp],sig=stk[--sp]; stk[sp++]=k_signal(sig,h); }
            else if(s==18){ if(!curproc->insig) vm_exit(1); curproc->insig=0; pc=curproc->sigpc; sp=curproc->sigsp; curproc->vmpc=(short)pc; curproc->vmsp=(unsigned char)sp; }
            else if(s==19) stk[sp++]=k_getpgrp();
            else if(s==20){ int pg=stk[--sp],pid=stk[--sp]; stk[sp++]=k_setpgid(pid,pg); }
            else if(s==21){ int r=k_fork_vm(pc,sp); stk[sp++]=r; }
            else if(s==22){ int ad=stk[--sp]; char*path=(char*)data+(ad&255); int ino=path_lookup(path,curproc->cwd); int cl2,dlen2,i2; const unsigned char*img2;
                int ok=1;
                if(ino<0 || itab[ino].type!=T_FILE){ curproc->errno=ENOENT; ok=0; }
                else if(!perm_ok(ino,1)){ curproc->errno=EACCES; ok=0; }
                else if(image_ok(itab[ino].data,itab[ino].size)<0){ curproc->errno=ENOEXEC; ok=0; }
                if(!ok){ stk[sp++]=-1; }
                else {
                    img2=itab[ino].data; cl2=img2[2]|(img2[3]<<8); dlen2=img2[4]|(img2[5]<<8);
                    { const char*base=path; const char*q=path; while(*q){ if(*q=='/') base=q+1; q++; } scopy(curproc->name,base,10); }
                    { int ss; for(ss=0;ss<NSIG;ss++) if(curproc->sigh[ss]>SIG_IGN) curproc->sigh[ss]=SIG_DFL; }
                    curproc->sigpend=0; curproc->insig=0; curproc->sigpc=0; curproc->sigsp=0;
                    curproc->vmino=(signed char)ino; curproc->codelen=(short)cl2;
                    curproc->vmpc=0; curproc->vmsp=0; curproc->vargc=1; curproc->vargv=0;
                    for(i2=0;i2<256;i2++) data[i2]=0;
                    for(i2=0;i2<dlen2 && i2<256;i2++) data[i2]=img2[6+cl2+i2];
                    code=img2+6; clen=cl2; pc=0; sp=0;
                    continue;
                }
            }
            else if(s==23){ int dst=stk[--sp]; int st=0; int r=k_wait(-1,&st);
                if(r>=0){ data[dst&255]=(unsigned char)(st&255); data[(dst+1)&255]=(unsigned char)((st>>8)&255); }
                stk[sp++]=r; }
            else if(s==24){ int dst=stk[--sp]; int pf[2]; int r=k_pipe(pf);
                if(r<0) stk[sp++]=-1; else { data[dst&255]=(unsigned char)pf[1]; stk[sp++]=pf[0]; } }
            else if(s==25){ int fd=stk[--sp]; stk[sp++]=k_dup(fd); }
            else if(s==26){ int nfd=stk[--sp],ofd=stk[--sp]; stk[sp++]=k_dup2(ofd,nfd); }
            else if(s==27){ int wh=stk[--sp],off=stk[--sp],fd=stk[--sp]; stk[sp++]=k_lseek(fd,off,wh); }
            else if(s==28){ int ad=stk[--sp]; stk[sp++]=path_unlink((char*)data+(ad&255),curproc->cwd); }
            else if(s==29){ int ad=stk[--sp]; int ino=path_create((char*)data+(ad&255),T_DIR,curproc->cwd); stk[sp++]=(ino<0)?-1:0; }
            else if(s==30){ int ad=stk[--sp]; stk[sp++]=k_rmdir((char*)data+(ad&255)); }
            else if(s==31){ int na=stk[--sp],oa=stk[--sp]; stk[sp++]=path_link((char*)data+(oa&255),(char*)data+(na&255),curproc->cwd); }
            else if(s==32){ int md=stk[--sp],ad=stk[--sp]; stk[sp++]=k_chmod((char*)data+(ad&255),(unsigned short)md); }
            else if(s==33){ int u=stk[--sp]; stk[sp++]=(k_seteuid(u)<0)?-1:0; }
            else if(s==34){ stk[sp++]=curproc->euid; }
            else if(s==35){ stk[sp++]=curproc->uid; }
            else vm_exit(1);
        }
        else if(op==0x10) stk[sp++]=data[code[pc++]];
        else if(op==0x11) data[code[pc++]]=(unsigned char)stk[--sp];
        else vm_exit(1);
        if(pc<0||pc>clen) vm_exit(1);
    }
}

/* ===================================================================== */
/*  COMMAND I/O HELPERS                                                  */
/* ===================================================================== */
static void wc_out(int ch){ char c=(char)ch; k_write(1,&c,1); }
static void w_out(const char*s){ k_write(1,s,slen(s)); }
static void e_out(const char*s){ k_write(2,s,slen(s)); }
static void w_uint(unsigned v){ char b[12]; int n=0; if(!v){ wc_out('0'); return; } while(v){ int q=0; while(v>=10){ v-=10; q++; } b[n++]=(char)('0'+(int)v); v=(unsigned)q; } while(n) wc_out(b[--n]); }
static void w_oct(unsigned v){ char b[12]; int n=0; if(!v){ wc_out('0'); return; } while(v){ int q=0; while(v>=8){ v-=8; q++; } b[n++]=(char)('0'+(int)v); v=(unsigned)q; } while(n) wc_out(b[--n]); }
static void w_2d(unsigned v){ if(v<10) wc_out('0'); w_uint(v); }
static int r_getc(int fd){ char c; int r=k_read(fd,&c,1); return (r<=0)?-1:(int)(unsigned char)c; }
static int open_in(const char*name){ int fd=k_open(name,O_RDONLY); if(fd<0){ e_out(name); e_out(curproc->errno==EACCES?": Permission denied\r\n":": No such file\r\n"); } return fd; }

/* ===================================================================== */
/*  BUILT-IN COMMANDS (run in a forked child)                            */
/* ===================================================================== */
static char *tok[16]; static int tokc;
static void cmd_ls(void){ int i,n=dir_nents(curproc->cwd); for(i=0;i<n;i++){ char*p=dir_nth(curproc->cwd,i); if(p[0]&&!streq(p,".")&&!streq(p,"..")){ w_out(p); wc_out('\r'); wc_out('\n'); } } }
static void cmd_cat(void){ char b[128]; int r; if(tokc>1){ int k; for(k=1;k<tokc;k++){ int fd=open_in(tok[k]); if(fd<0) continue; while((r=k_read(fd,b,128))>0) k_write(1,b,r); k_close(fd); } } else { while((r=k_read(0,b,128))>0) k_write(1,b,r); } }
static void cmd_echo(void){ int k; for(k=1;k<tokc;k++){ if(k>1) wc_out(' '); w_out(tok[k]); } wc_out('\r'); wc_out('\n'); }
static void cmd_rm(void){ if(tokc<2){ e_out("rm: missing operand\r\n"); return; } if(path_unlink(tok[1],curproc->cwd)<0){ e_out("rm: "); e_out(tok[1]); e_out(": cannot remove\r\n"); } }
static void cmd_mkdir(void){ if(tokc<2){ e_out("usage: mkdir dir\r\n"); return; } if(path_create(tok[1],T_DIR,curproc->cwd)<0){ e_out("mkdir: failed\r\n"); } }
static void cmd_cp(void){
    int in,out,r; char b[64]; int si,di;
    if(tokc<3){ e_out("usage: cp src dst\r\n"); return; }
    si=path_lookup(tok[1],curproc->cwd); di=path_lookup(tok[2],curproc->cwd);
    if(si>=0 && si==di){ e_out("cp: same file\r\n"); return; }
    in=k_open(tok[1],O_RDONLY);
    if(in<0){ e_out("cp: cannot open "); e_out(tok[1]); e_out("\r\n"); return; }
    out=k_open(tok[2],O_WRONLY|O_CREAT|O_TRUNC);
    if(out<0){ k_close(in); e_out("cp: cannot create "); e_out(tok[2]); e_out("\r\n"); return; }
    while((r=k_read(in,b,64))>0){ if(k_write(out,b,r)!=r) break; }
    k_close(in); k_close(out);
}
static void cmd_mv(void){
    if(tokc<3){ e_out("usage: mv src dst\r\n"); return; }
    if(k_rename(tok[1],tok[2])<0) e_out("mv: failed\r\n");
}
static void cmd_wc(void){ unsigned lines=0,words=0,bytes=0; int c,inw=0,fd=0,own=0; if(tokc>1){ fd=open_in(tok[1]); if(fd<0) return; own=1; } while((c=r_getc(fd))>=0){ bytes++; if(c=='\n') lines++; if(c==' '||c=='\n'||c=='\t'||c=='\r') inw=0; else if(!inw){ inw=1; words++; } } if(own) k_close(fd); w_uint(lines); wc_out(' '); w_uint(words); wc_out(' '); w_uint(bytes); wc_out('\r'); wc_out('\n'); }
static void cmd_grep(void){ char line[128]; int ln=0,c,fd=0,own=0; if(tokc<2){ e_out("usage: grep pat [file]\r\n"); return; } if(tokc>2){ fd=open_in(tok[2]); if(fd<0) return; own=1; } for(;;){ c=r_getc(fd); if(c==-1||c=='\n'){ line[ln]=0; if(ln>0&&contains(line,tok[1])){ w_out(line); wc_out('\r'); wc_out('\n'); } ln=0; if(c==-1) break; } else if(c!='\r'){ if(ln<127) line[ln++]=(char)c; } } if(own) k_close(fd); }
static void cmd_head(void){ char line[128]; int ln=0,c,n=0,fd=0,own=0; if(tokc>1){ fd=open_in(tok[1]); if(fd<0) return; own=1; } for(;;){ c=r_getc(fd); if(c==-1||c=='\n'){ line[ln]=0; if(ln>0){ w_out(line); wc_out('\r'); wc_out('\n'); n++; } ln=0; if(c==-1||n>=10) break; } else if(c!='\r'){ if(ln<127) line[ln++]=(char)c; } } if(own) k_close(fd); }
static void cmd_ps(void){ int i; struct Proc*p; w_out(" PID  S STAT COMMAND\r\n"); for(i=0;i<NPROC;i++){ p=&pt[i]; if(!p->used) continue; wc_out(' '); if(p->pid<10) wc_out(' '); w_uint((unsigned)p->pid); w_out("  "); wc_out(p->state==ST_ZOMBIE?'Z':p->state==ST_SLEEP?'S':p->state==ST_READY?'R':'O'); w_out("    "); w_out(p->name); wc_out('\r'); wc_out('\n'); } }
static void clock_hms(unsigned*h,unsigned*m,unsigned*s){ unsigned secs=0,t=fcount; while(t>=60){ t-=60; secs++; } unsigned hms=3u*3600u+14u*60u+7u+secs; while(hms>=86400u) hms-=86400u; *h=0; while(hms>=3600u){ hms-=3600u; (*h)++; } *m=0; while(hms>=60u){ hms-=60u; (*m)++; } *s=hms; }
static void cmd_date(void){ unsigned h,m,s; clock_hms(&h,&m,&s); w_out("Fri Dec 26 "); w_2d(h); wc_out(':'); w_2d(m); wc_out(':'); w_2d(s); w_out(" PST 2026\r\n"); }
static void cmd_uptime(void){ unsigned secs=0,t=fcount; while(t>=60){ t-=60; secs++; } w_out(" 3:14AM  up "); w_uint(secs); w_out(" secs\r\n"); }
static void cmd_uname(void){ w_out(tokc>1?"2.11BSD-kernel node 2.11 #1: PGA-11\r\n":"2.11BSD-kernel\r\n"); }
static void cmd_who(void){ unsigned h,m,s; clock_hms(&h,&m,&s); w_out("root     tty00     Dec 26 "); w_2d(h); wc_out(':'); w_2d(m); wc_out('\r'); wc_out('\n'); }
static void cmd_mem(void){ w_out("framebuffer = "); w_uint((unsigned)(SW*SH)); w_out(" bytes\r\n"); w_out("kern objects= "); w_uint((unsigned)(sizeof(pt)+sizeof(ofile)+sizeof(ptab)+sizeof(itab))); w_out(" bytes\r\n"); w_out("NPROC="); w_uint(NPROC); w_out(" NINODE="); w_uint(NINODE); w_out(" NPIPE="); w_uint(NPIPE); w_out("\r\n"); }
static unsigned blocks_of(int b){ int r=b,n=0; while(r>0){ r-=(r>=512)?512:r; n++; } return (unsigned)n; }
static void cmd_df(void){ int i,nents=dir_nents(0), used=0; for(i=1;i<NINODE;i++) if(itab[i].type!=T_FREE) used++; w_out("Filesystem  512-blocks  Used  Avail Capacity\r\n"); w_out("/dev/ram0          "); w_uint(NINODE); w_out("     "); w_uint((unsigned)used); w_out("     "); w_uint((unsigned)(NINODE-used)); w_out("      "); { unsigned pct=0,t=(unsigned)used*100u; while(t>=NINODE){ t-=NINODE; pct++; } w_uint(pct); } w_out("%\r\n"); (void)nents; (void)blocks_of; }
static void cmd_sync(void){ w_out("syncing... filesystem is memory resident\r\n"); }
static void cmd_clear(void){ scr_clear(); }
static void cmd_pwd(void){ char b[64]; k_getcwd(b,64); w_out(b); wc_out('\r'); wc_out('\n'); }
static void put_perm(unsigned short m){ int i; for(i=0;i<9;i++){ int j=i, bit=1<<(8-i); if(j>=6) j-=6; else if(j>=3) j-=3; wc_out((m&bit)?"rwx"[j]:'-'); } }
static void cmd_stat(void){
    struct kstat st; int ino;
    if(tokc<2){ e_out("usage: stat file\r\n"); return; }
    ino=path_lookup(tok[1],curproc->cwd);
    if(ino<0||k_stat(tok[1],&st)<0){ e_out("stat: "); e_out(tok[1]); e_out(": No such file\r\n"); return; }
    { int t=st.mode&S_IFMT; w_out(t==S_IFDIR?"dir ":(t==S_IFCHR)?"chr ":"reg "); }
    put_perm((unsigned short)(st.mode&0777));
    w_out("  nlink="); w_uint(st.nlink);
    w_out(" uid="); w_uint(st.uid); w_out(" gid="); w_uint(st.gid);
    w_out(" size="); w_uint((unsigned)st.size); w_out(" ino="); w_uint((unsigned)ino);
    wc_out('\r'); wc_out('\n');
}
static void cmd_chmod(void){
    int i;
    if(tokc<3){ e_out("usage: chmod mode file...\r\n"); return; }
    { unsigned short m=0; const char*s=tok[1]; int v=0; while(*s>='0'&&*s<='7'){ v=v*8+(*s-'0'); s++; } m=(unsigned short)v;
      for(i=2;i<tokc;i++) if(k_chmod(tok[i],m)<0){ e_out("chmod: "); e_out(tok[i]); e_out(": failed\r\n"); } }
}
static void cmd_chown(void){
    int i;
    if(tokc<3){ e_out("usage: chown uid file...\r\n"); return; }
    { int uid=0; const char*s=tok[1]; while(*s>='0'&&*s<='9'){ uid=uid*10+(*s-'0'); s++; }
      for(i=2;i<tokc;i++) if(k_chown(tok[i],uid,-1)<0){ e_out("chown: "); e_out(tok[i]); e_out(": failed\r\n"); } }
}
static void cmd_ln(void){ if(tokc<3){ e_out("usage: ln old new\r\n"); return; } if(path_link(tok[1],tok[2],curproc->cwd)<0) e_out("ln: failed\r\n"); }
static void cmd_rmdir(void){ if(tokc<2){ e_out("usage: rmdir dir\r\n"); return; } if(k_rmdir(tok[1])<0){ e_out("rmdir: "); e_out(tok[1]); e_out(": failed\r\n"); } }
static void cmd_mknod(void){ if(tokc<2){ e_out("usage: mknod name [c]\r\n"); return; } if(k_mknod(tok[1],(unsigned short)(S_IFCHR|0666),DEV_NULL)<0) e_out("mknod: failed\r\n"); }
static void cmd_umask(void){ if(tokc>1){ int v=0; const char*s=tok[1]; while(*s>='0'&&*s<='7'){ v=v*8+(*s-'0'); s++; } k_umask(v); return; } wc_out('0'); w_oct(curproc->umask); wc_out('\r'); wc_out('\n'); }
static void cmd_seteuid(void){
    int uid=0; const char*s;
    if(tokc<2){ e_out("usage: seteuid uid\r\n"); return; }
    s=tok[1]; if(*s<'0'||*s>'9'){ e_out("seteuid: invalid uid\r\n"); return; }
    while(*s>='0'&&*s<='9'){ uid=uid*10+(*s-'0'); s++; }
    if(k_seteuid(uid)<0) e_out("seteuid: operation not permitted\r\n");
}
static void cmd_setuid(void){
    int uid=0; const char*s;
    if(tokc<2){ e_out("usage: setuid uid\r\n"); return; }
    s=tok[1]; if(*s<'0'||*s>'9'){ e_out("setuid: invalid uid\r\n"); return; }
    while(*s>='0'&&*s<='9'){ uid=uid*10+(*s-'0'); s++; }
    if(k_setuid(uid)<0) e_out("setuid: operation not permitted\r\n");
}
static void cmd_id(void){ w_out("uid="); w_uint(curproc->euid); w_out(" gid="); w_uint(curproc->egid); w_out(" ppid="); w_uint((unsigned)curproc->ppid); wc_out('\r'); wc_out('\n'); }
static void cmd_kill(void){
    int i=1, sig=SIGTERM;
    if(tokc<2){ e_out("usage: kill [-sig] pid...\r\n"); return; }
    if(tok[1][0]=='-' && tok[1][1]){
        int v=0; const char*s=tok[1]+1; while(*s>='0'&&*s<='9'){ v=v*10+(*s-'0'); s++; } sig=v; i=2;
    } else if(tokc>2){
        int v=0; const char*s=tok[2]; while(*s>='0'&&*s<='9'){ v=v*10+(*s-'0'); s++; } sig=v;
    }
    if(i>=tokc){ e_out("usage: kill [-sig] pid...\r\n"); return; }
    for(;i<tokc;i++){
        int v=0, neg=0; const char*s=tok[i];
        if(*s=='-'){ neg=1; s++; }
        while(*s>='0'&&*s<='9'){ v=v*10+(*s-'0'); s++; }
        if(neg) v=-v;
        if(k_kill(v,sig)<0){ e_out("kill: "); e_out(tok[i]); e_out(": failed\r\n"); }
    }
}
static void cmd_help(void){
    w_out("cat f     copy files to stdout     cp a b  copy\r\n");
    w_out("df        filesystem usage         echo s  write text\r\n");
    w_out("ed f      line editor              grep p f  search\r\n");
    w_out("head f    first 10 lines           ls      list (program)\r\n");
    w_out("man c     manual                   mkdir d make dir\r\n");
    w_out("mv a b    rename                   ps      process table\r\n");
    w_out("rm f      remove                   sync    flush\r\n");
    w_out("uname     system name              uptime  time up\r\n");
    w_out("wc f      count lines/words/bytes  date    clock\r\n");
    w_out("stat f    inode metadata           chmod m f set mode\r\n");
    w_out("chown u f change owner             ln a b  hard link\r\n");
    w_out("rmdir d   remove dir               mknod n make device\r\n");
    w_out("umask [m] set perm mask            id      uid/gid/ppid\r\n");
    w_out("pwd       print cwd (/bin program)\r\n");
    w_out("kill [-s] p send signal to pid (0=group)\r\n");
    w_out("seteuid u change effective uid (su u, setuid u)\r\n");
    w_out("shell: a ; b   a | b   a > f   a < f   (paths /dir/file)\r\n");
}
static void cmd_man(void){ if(tokc<2){ e_out("usage: man cmd\r\n"); return; } if(streq(tok[1],"fork")) w_out("FORK(2)  duplicate the calling process; child returns 0\r\n"); else if(streq(tok[1],"exec")) w_out("EXEC(2)  replace image with program file /bin/<name>\r\n"); else if(streq(tok[1],"pipe")) w_out("PIPE(2)  create a byte stream; read blocks, EOF when writers close\r\n"); else if(streq(tok[1],"kill")) w_out("KILL(2)  send a signal: kill(pid,sig); pid 0 = own group\r\n"); else if(streq(tok[1],"signal")) w_out("SIGNAL(2) install handler (VM PC or 0=DFL/1=IGN); SIGKILL uncatchable\r\n"); else if(streq(tok[1],"ls")) w_out("LS(1)  list directory entries (a program, exec'd from /bin)\r\n"); else if(streq(tok[1],"cat")) w_out("CAT(1)  copy files/stdin to stdout (a program)\r\n"); else { e_out("No manual entry for "); e_out(tok[1]); e_out("\r\n"); } }

/* ed */
#define EDL 36
#define EDC 72
static char edl[EDL][EDC]; static int edn,edcur,edbytes;
static int ed_rl(char*buf,int cap){ char c; int n=0; for(;;){ int r=k_read(0,&c,1); if(r<=0){ buf[n]=0; return -1; } if(c=='\r'||c=='\n'){ buf[n]=0; return n; } if(n<cap-1) buf[n++]=c; } }
static int ed_load(const char*path){
    int fd=k_open(path,O_RDWR|O_CREAT), i=0,j=0,bytes=0,r; char c;
    edn=0; edbytes=0;
    if(fd<0) return -1;
    while((r=k_read(fd,&c,1))>0){ bytes++;
        if(c=='\n'){ if(i<EDL){ edl[i][j]=0; i++; } j=0; }
        else if(c!='\r'){ if(i<EDL && j<EDC-1) edl[i][j++]=c; }
    }
    if(j>0&&i<EDL){ edl[i][j]=0; i++; }
    edn=i; edcur=edn?edn:0; edbytes=bytes;
    k_close(fd); return 0;
}
static int ed_save(const char*path){
    int fd=k_open(path,O_WRONLY|O_CREAT|O_TRUNC), i,j,bytes=0; char c;
    if(fd<0) return -1;
    for(i=0;i<edn;i++){
        for(j=0;edl[i][j];j++){ c=edl[i][j]; if(k_write(fd,&c,1)!=1){ k_close(fd); return -1; } bytes++; }
        c='\n'; if(k_write(fd,&c,1)!=1){ k_close(fd); return -1; } bytes++;
    }
    k_close(fd); return bytes;
}
static void ed_insert(int after){ char buf[EDC]; int at=after?edcur:edcur-1; if(at<0) at=0; if(at>edn) at=edn; for(;;){ if(ed_rl(buf,EDC)<0) break; if(streq(buf,".")) break; if(edn>=EDL){ e_out("?\r\n"); break; } { int k; for(k=edn;k>at;k--){ int j; for(j=0;j<EDC;j++) edl[k][j]=edl[k-1][j]; } } { int j=0; while(buf[j]&&j<EDC-1){ edl[at][j]=buf[j]; j++; } edl[at][j]=0; } edn++; at++; edcur=at; } }
static void cmd_ed(void){
    char buf[EDC]; char path[64]; int has=0;
    if(tokc>1){ int k=0; while(tok[1][k]&&k<63){ path[k]=tok[1][k]; k++; } path[k]=0; has=1;
        if(ed_load(path)<0){ e_out("ed: cannot open\r\n"); return; }
        w_uint((unsigned)edbytes); w_out(" bytes\r\n"); }
    for(;;){
        if(ed_rl(buf,EDC)<0) break;
        if(buf[0]>='0'&&buf[0]<='9'){ int v=0,k=0; while(buf[k]>='0'&&buf[k]<='9'){ v=v*10+(buf[k]-'0'); k++; } edcur=v; if(k<slen(buf)&&buf[k]=='p'){ if(edcur>=1&&edcur<=edn) w_out(edl[edcur-1]); wc_out('\r'); wc_out('\n'); } continue; }
        if(streq(buf,"$p")||streq(buf,"$")){ if(edn>0) edcur=edn; if(streq(buf,"$p")&&edn>0){ w_out(edl[edn-1]); wc_out('\r'); wc_out('\n'); } continue; }
        if(streq(buf,"p")||streq(buf,",p")||streq(buf,"1,$p")){ int i; for(i=0;i<edn;i++){ w_out(edl[i]); wc_out('\r'); wc_out('\n'); } continue; }
        if(streq(buf,"a")){ ed_insert(1); continue; }
        if(streq(buf,"i")){ ed_insert(0); continue; }
        if(streq(buf,"d")){ int k; if(edn==0||edcur<1){ e_out("?\r\n"); continue; } for(k=edcur-1;k<edn-1;k++){ int j; for(j=0;j<EDC;j++) edl[k][j]=edl[k+1][j]; } edn--; if(edcur>edn) edcur=edn; continue; }
        if(streq(buf,"w")){ if(!has){ e_out("?\r\n"); continue; } { int n=ed_save(path); if(n<0){ e_out("?\r\n"); continue; } w_uint((unsigned)n); w_out(" bytes written\r\n"); } continue; }
        if(streq(buf,"q")) break;
        if(buf[0]==0) continue;
        e_out("?\r\n");
    }
}

static void run_builtin(char**av){
    tokc=0; while(av[tokc]&&tokc<16){ tok[tokc]=av[tokc]; tokc++; }
    if(tokc==0) return;
    if(streq(tok[0],"ls")) cmd_ls();
    else if(streq(tok[0],"cat")) cmd_cat();
    else if(streq(tok[0],"echo")) cmd_echo();
    else if(streq(tok[0],"rm")) cmd_rm();
    else if(streq(tok[0],"mkdir")) cmd_mkdir();
    else if(streq(tok[0],"rmdir")) cmd_rmdir();
    else if(streq(tok[0],"ln")) cmd_ln();
    else if(streq(tok[0],"chmod")) cmd_chmod();
    else if(streq(tok[0],"chown")) cmd_chown();
    else if(streq(tok[0],"stat")) cmd_stat();
    else if(streq(tok[0],"mknod")) cmd_mknod();
    else if(streq(tok[0],"umask")) cmd_umask();
    else if(streq(tok[0],"seteuid")||streq(tok[0],"su")) cmd_seteuid();
    else if(streq(tok[0],"setuid")) cmd_setuid();
    else if(streq(tok[0],"id")) cmd_id();
    else if(streq(tok[0],"kill")) cmd_kill();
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
    else if(streq(tok[0],"help")) cmd_help();
    else if(streq(tok[0],"man")) cmd_man();
    else { e_out(tok[0]); e_out(": command not found\r\n"); }
}

/* ===================================================================== */
/*  SHELL: fork + exec + dup2                                            */
/* ===================================================================== */
static char mtok[32][2]; static int mtokn;
static int is_meta(int c){ return c=='|'||c=='>'||c=='<'; }
static int tokenize(char*s,char**out,int max){
    int n=0; mtokn=0;
    for(;;){
        while(*s==' '||*s=='\t') s++;
        if(!*s) break;
        if(n>=max) break;
        if(is_meta(*s)){ mtok[mtokn][0]=*s; mtok[mtokn][1]=0; out[n++]=mtok[mtokn]; mtokn=(mtokn+1)&31; s++; continue; }
        out[n++]=s;
        while(*s && *s!=' ' && *s!='\t' && !is_meta(*s)) s++;
        if(!*s) break;
        { char d=*s; *s=0; s++; if(is_meta(d)){ mtok[mtokn][0]=d; mtok[mtokn][1]=0; if(n<max) out[n++]=mtok[mtokn]; mtokn=(mtokn+1)&31; } }
    }
    return n;
}
static char job_pids[4]; static int job_np;
static int run_job(char*l){
    static char *T[32]; int nt,i,s,ns=0; char *infile=0,*outfile=0;
    static char *stg[4][16]; static int sc[4]; static int pids[4]; int np=0; int prev; int f; int toolong=0; short jg=0;
    nt=tokenize(l,T,32); if(nt==0) return 0;
    sc[0]=0;
    for(i=0;i<nt;i++){
        if(streq(T[i],"|")){ if(ns<2){ ns++; sc[ns]=0; } else toolong=1; }
        else if(streq(T[i],">")){ if(i+1<nt) outfile=T[++i]; }
        else if(streq(T[i],"<")){ if(i+1<nt) infile=T[++i]; }
        else { if(sc[ns]<15) stg[ns][sc[ns]++]=T[i]; }
    }
    for(i=0;i<=ns;i++) stg[i][sc[i]]=0;
    if(sc[0]==0) return 0;
    if(toolong){ e_out("too many pipeline stages\r\n"); return 1; }

    /* shell built-ins that must run in the shell process (no pipe/redir) */
    if(ns==0 && !infile && !outfile){
        if(streq(stg[0][0],"cd")){ const char*dir=(sc[0]>1)?stg[0][1]:"/"; if(k_chdir(dir)<0) e_out("cd: no such directory\r\n"); return 0; }
        if(streq(stg[0][0],"umask")){ run_builtin(stg[0]); return 0; }
        if(streq(stg[0][0],"seteuid")||streq(stg[0][0],"setuid")||streq(stg[0][0],"su")){ run_builtin(stg[0]); return 0; }
        if(streq(stg[0][0],"exit")||streq(stg[0][0],"logout")){ cons_str("logout\r\n"); curproc->cwd=0; return 2; }
    }

    prev=-1;
    for(s=0;s<=ns;s++){
        int pf[2]; pf[0]=pf[1]=-1;
        int infd,outfd,pid;
        if(s<ns) k_pipe(pf);
        if(s==0) infd = infile? k_open(infile,O_RDONLY) : k_dup(0);
        else infd = prev;
        if(s<ns) outfd=pf[1];
        else outfd=outfile? k_open(outfile,O_CREAT|O_WRONLY|O_TRUNC) : k_dup(1);
        if(infd<0){ e_out(infile); e_out(": cannot open\r\n"); return 1; }
        if(outfd<0){ e_out(outfile); e_out(": cannot create\r\n"); return 1; }
        pid=sys_fork();
        if(pid==0){
            char path[64]; int k=0,j=0,slash=0; const char*name=stg[s][0];
            k_dup2(infd,0); k_dup2(outfd,1);
            for(f=3;f<NOFILE;f++) if(curproc->fd[f]>=0) k_close(f);
            while(name[j]){ if(name[j]=='/') slash=1; j++; }
            if(slash){
                for(k=0;name[k]&&k<63;k++) path[k]=name[k];
                path[k]=0;
                k_exec(path, stg[s]);
            } else {
                const char*src="/bin/";
                while(src[k]){ path[k]=src[k]; k++; }
                j=0; while(name[j]&&k<63){ path[k++]=name[j++]; } path[k]=0;
                if(path_lookup(path,curproc->cwd)>=0) k_exec(path, stg[s]);
            }
            run_builtin(stg[s]);
            k_exit(0);
        }
        if(pid<0){ e_out("fork: failed\r\n"); if(infd>=0) k_close(infd); if(outfd>=0) k_close(outfd); if(s<ns){ k_close(pf[0]); k_close(pf[1]); } break; }
        if(pid>0){ if(np<4) pids[np++]=(int)pid; if(s==0) jg=(short)pid; k_setpgid(pid,(int)jg); }
        /* parent closes its copies */
        if(s==0) k_close(infd); else k_close(prev);
        if(s<ns){ k_close(pf[1]); prev=pf[0]; } else { k_close(outfd); prev=-1; }
    }
    job_np=np; for(i=0;i<np;i++) job_pids[i]=(char)pids[i];
    fgpgrp=jg;
    for(i=0;i<np;i++){ int st; k_wait(pids[i],&st); }
    fgpgrp=0; job_np=0;
    return 0;
}
static int run_line(char*l){
    for(;;){
        char*semi=fchar(l,';'); int rc;
        if(semi)*semi=0;
        rc=run_job(l);
        if(rc==2) return 2;
        if(!semi) break;
        l=semi+1;
    }
    return 0;
}

/* ===================================================================== */
/*  BOOT                                                                 */
/* ===================================================================== */
static void seed(void){
    int d,b,dv,dn,io;
    dir_init(0,0);                 /* root '/' */
    itab[0].mode=(unsigned short)(S_IFDIR|0755); itab[0].uid=0; itab[0].gid=0; itab[0].nlink=1;
    d=ino_alloc(T_DIR); dir_init(d,0); dir_add(0,"dev",d);
    dv=ino_alloc(T_DEV); itab[dv].dev=DEV_CONSOLE; dir_add(d,"tty",dv);
    dn=ino_alloc(T_DEV); itab[dn].dev=DEV_NULL;    dir_add(d,"null",dn);
    b=ino_alloc(T_DIR); dir_init(b,0); dir_add(0,"bin",b);
    io=ino_seed_bytes("/bin/echo", PROG_echo, PROG_echo_LEN); if(io>=0) itab[io].mode=S_IFREG|0755;
    io=ino_seed_bytes("/bin/cat",  PROG_cat,  PROG_cat_LEN);  if(io>=0) itab[io].mode=S_IFREG|0755;
    io=ino_seed_bytes("/bin/ls",   PROG_ls,   PROG_ls_LEN);   if(io>=0) itab[io].mode=S_IFREG|0755;
    io=ino_seed_bytes("/bin/pwd",  PROG_pwd,  PROG_pwd_LEN);  if(io>=0) itab[io].mode=S_IFREG|0755;
    ino_seed_file("/readme",
        "MINI-UNIX (complete minimal Unix) on the NodeMCU PC.\r\n"
        "Real fork/exec/wait, a hierarchical FS, /dev/tty, pipes and dup2.\r\n"
        "echo, cat, ls, pwd are programs in /bin loaded by exec.  Try:\r\n"
        "  echo hello > note\r\n"
        "  cat note\r\n"
        "  cat readme | grep real\r\n"
        "  ls | wc\r\n"
        "  stat readme\r\n"
        "  chmod 600 note\r\n"
        "  ln note hard\r\n"
        "  pwd\r\n");
    ino_seed_file("/motd","Welcome to 2.11BSD-kernel mini-UNIX.\r\n");
    ino_seed_file("/passwd","root::0:0:Operator:/:/bin/sh\r\n");
}
static void banner(void){
    scr_clear(); cons_out('\r'); cons_out('\n');
    cons_str("2.11BSD-kernel mini-UNIX #1: Fri Dec 26 03:14:07 PST 2026\r\n");
    cons_str("complete minimal Unix: fork/exec/wait, hierarchical FS, perms+links, /dev/tty\r\n\r\n");
}
static void shell_readline(char*buf,int cap){ char c; int n=0; for(;;){ int r=k_read(0,&c,1); if(r<=0){ buf[n]=0; return; } if(c=='\r'||c=='\n'){ buf[n]=0; return; } if(n<cap-1) buf[n++]=(char)c; } }

int main(void){
    int i;
    GPIO_EN=(1u<<PIN_R)|(1u<<PIN_G)|(1u<<PIN_B)|(1u<<PIN_HS)|(1u<<PIN_VS);
    GPIO_OUT=SYNC_HI;
    __asm__ volatile("wsr.vecbase %0" : : "a"(_vectors));
    __asm__ volatile("wsr.ps %0" : : "a"(0));
    ps2_lastclk=1;
    FRC1_LOAD=LINE_CYCLES; FRC1_CTRL=0x40u|0x80u; vline=0; fcount=0;
    __asm__ volatile("wsr.intenable %0" : : "a"(1u));
    uart_init();

    for(i=0;i<NINODE;i++) itab[i].type=T_FREE;
    for(i=0;i<NOFILES;i++) ofile[i].type=FT_FREE;
    for(i=0;i<NPIPE;i++) ptab[i].used=0;
    for(i=0;i<NPROC;i++) pt[i].used=0;
    ofile[TTY_OFILE].type=FT_TTY; ofile[TTY_OFILE].flags=FREAD|FWRITE; ofile[TTY_OFILE].ref=30000; ofile[TTY_OFILE].ino=-1; ofile[TTY_OFILE].pipe=-1; ofile[TTY_OFILE].off=0;

    nextpid=0; fgpgrp=0;
    /* pid 1: init — reap orphaned zombies reparented to it */
    pt[1].used=1; pt[1].state=ST_READY; pt[1].blk=BK_NONE; pt[1].pid=(short)++nextpid; pt[1].pgid=pt[1].pid; pt[1].ppid=0; pt[1].cwd=0;
    pt[1].uid=pt[1].euid=pt[1].gid=pt[1].egid=0; pt[1].umask=022; pt[1].errno=0; pt[1].waitpid=-1; pt[1].exitcode=0; pt[1].signaled=0; pt[1].insig=0; pt[1].sigpend=0; pt[1].codelen=0; pt[1].vmino=-1; pt[1].vargc=0; pt[1].vargv=0;
    { int k; for(k=0;k<NSIG;k++) pt[1].sigh[k]=SIG_DFL; for(k=0;k<NOFILE;k++) pt[1].fd[k]=-1; }
    scopy(pt[1].name,"init",10);
    pt[1].stacktop=((unsigned)pt[1].stack+PSTACK)&~15u;
    { unsigned *fr=(unsigned*)(pt[1].stacktop-64); int k; for(k=0;k<16;k++) fr[k]=0; fr[0]=(unsigned)init_main; pt[1].sp=(void*)fr; }
    /* pid 2: shell (runs on the boot stack) */
    pt[0].used=1; pt[0].state=ST_RUN; pt[0].pid=(short)++nextpid; pt[0].pgid=pt[0].pid; pt[0].blk=BK_NONE; pt[0].cwd=0;
    pt[0].ppid=0; pt[0].uid=0; pt[0].euid=0; pt[0].gid=0; pt[0].egid=0; pt[0].umask=022; pt[0].errno=0; pt[0].waitpid=-1; pt[0].exitcode=0; pt[0].signaled=0; pt[0].insig=0; pt[0].sigpend=0; pt[0].codelen=0; pt[0].vmino=-1; pt[0].vargc=0; pt[0].vargv=0;
    { int k; for(k=0;k<NSIG;k++) pt[0].sigh[k]=SIG_DFL; }
    scopy(pt[0].name,"sh",10);
    for(i=0;i<NOFILE;i++) pt[0].fd[i]=-1;
    pt[0].fd[0]=TTY_OFILE; pt[0].fd[1]=TTY_OFILE; pt[0].fd[2]=TTY_OFILE;
    pt[0].stacktop=0x3FFFFFC0u;
    curidx=0; curproc=&pt[0];

    seed();
    banner();

    for(;;){
        static char buf[64];
        cons_str("node# ");
        shell_readline(buf,64);
        if(run_line(buf)==2) cons_str("logout\r\n");
    }
    return 0;
}
