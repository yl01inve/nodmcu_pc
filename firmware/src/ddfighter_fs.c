/* NodeMCU PC — DDFIGHTER 1 fighting game — FULL-SCREEN variant (real ESP8266).
 *
 * Same game/engine as ddfighter.c but tuned for a 640x480 full-screen raster on
 * an OVERCLOCKED (160 MHz) ESP8266:
 *   - the timer period is 5120 cycles (32 us @160 MHz), not 2560;
 *   - 480 active monitor lines are emitted (each 320x240 row is shown twice);
 *   - each output pixel is held ~2 monitor pixel-clocks so the 320-wide
 *     framebuffer fills the 640-wide active window (pixel doubling).
 * Measured (strict sim, 160 MHz): valid 31.25 kHz / 59.5 Hz, monitor locks,
 * fills ~553x448 of 640x480 at ~21 fps.  Filling the full 640 columns would
 * push the per-line ISR past the 5120-cycle budget, so ~86% width is the clean
 * limit (see BEAM_ENGINE.md / firmware/src for the analysis).
 * The board MUST be at 160 MHz (the demo exposes an 80/160 MHz switch). */

#include "ddf_data.h"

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

#define SW 320
#define SH 240
#define OH 480                 /* full-screen: 480 active monitor lines (line x2) */
#define OW 640                 /* full-screen: 640 active monitor columns (pixel x2) */
#define WX 32                 /* world (256 wide) centred in 320 */
#define CHR ddf_chr

/* build/version tag shown on the title screen (bump on every change) */
#define FWVER "BUILD R8 FS160"

/* ---------------- constants ---------------- */
#define BTN_A 0x80
#define BTN_B 0x40
#define BTN_SEL 0x20
#define BTN_START 0x10
#define BTN_UP 8
#define BTN_DOWN 4
#define BTN_LEFT 2
#define BTN_RIGHT 1

#define MINX 24
#define MAXX 232
#define MAXHP 96
#define MAXRAGE 64
#define JUMPLEN 36

#define ST_FREE 0
#define ST_JUMP 1
#define ST_ATTACK 2
#define ST_HIT 3
#define ST_BLOCK 4
#define ST_DOWN 5
#define ST_DASH 6
#define ST_FALL 7
#define ST_WIN 8
#define ST_DEAD 9

#define G_TITLE 0
#define G_SELECT 1
#define G_INTRO 2
#define G_FIGHT 3
#define G_KO 4
#define G_MATCH 5

#define M_LIGHT 0
#define M_HEAVY 1
#define M_THRUST 2
#define M_LOW 3
#define M_SWEEP 4
#define M_AIR 5
#define M_WAVE 6
#define M_RUSH 7
#define M_SUPER 8
#define M_THROW 9

#define F_LOW 1
#define F_HIGH 2
#define F_KD 4
#define F_HEAVY 8
#define F_PROJ 16
#define F_THROW 32
#define F_AIR 64

#define CORNER 97
#define DIGIT1 98
#define DIGIT2 99
#define WINMARK 58

/* scene: 0 title, 1 select, 2 stage */
static int scene = 0;

/* ---------------- game state ---------------- */
static struct {
    int gstate, gtimer, mode, level, paused, demo, idle_t, round;
    int clock, clock_sub, hitstop, o, shake, rng, frame, X, shx;
    int pchar[2], px[2], ph[2], pface[2], pstate[2], ptimer[2], pmove[2];
    int mvoff[2], phit[2], hp[2], prage[2], pwins[2];
    int pvx[2], psub[2], ppose[2], phold[2], pnew[2], pcrouch[2], pinv[2];
    int tap_dir[2], tap_t[2], down_t[2], jused[2];
    int ai_t[2], ai_pad[2], ai_cmd[2], res[2], jact[2], jx[2], jdir[2];
    int fx_type[3], fx_x[3], fx_y[3], fx_t[3];
    int pad[2], padprev[2], padnew[2], control[2];
    char msg[24];
} g;

static int held[2], latch[2];
static unsigned char sprPal[4][4];
static unsigned char *linebuf;                 /* -> current framebuffer row */
static int curLine;

/* full-frame buffer: game writes it, the timer ISR scans it out */
static unsigned char vga_fb[SH][SW];
static volatile int vline;

void isr_body(void);                           /* timer ISR body (see frame driver) */
extern char _vectors[];                        /* interrupt vector table (start.S) */

void* memcpy(void*d,const void*s,unsigned n){ unsigned char*dd=(unsigned char*)d; const unsigned char*ss=(const unsigned char*)s; while(n--)*dd++=*ss++; return d; }
void* memset(void*d,int c,unsigned n){ unsigned char*dd=(unsigned char*)d; while(n--)*dd++=(unsigned char)c; return d; }

static int absd(int a,int b){ return a>b?a-b:b-a; }
static int dist(void){ return absd(g.px[0],g.px[1]); }

static int rnd(void){
    int k;
    for(k=0;k<3;k++){
        int lo=g.rng&0xFF, hi=(g.rng>>8)&0xFF;
        int c=(lo>>7)&1, nlo=(lo<<1)&0xFF, nhi=((hi<<1)|c)&0xFF, c2=(hi>>7)&1;
        if(c2) nlo^=0x39;
        g.rng=(nhi<<8)|nlo;
    }
    return (g.rng&0xFF)^((g.rng>>8)&0xFF);
}

/* ---------------- input ---------------- */
static void readPads(void){
    int i;
    for(i=0;i<2;i++){ g.padprev[i]=g.pad[i]; g.pad[i]=held[i]; g.padnew[i]=(g.pad[i]&~g.padprev[i])|latch[i]; }
    latch[0]=latch[1]=0;
}

/* ---------------- moves ---------------- */
static void start_move(int mv){ int x=g.X;
    g.pmove[x]=mv; g.mvoff[x]=g.pchar[x]*10+mv;
    g.pstate[x]=ST_ATTACK; g.ptimer[x]=0; g.phit[x]=0;
}
static int try_super(void){ int x=g.X;
    if(g.prage[x]<MAXRAGE) return 0;
    if(g.ai_cmd[x]==M_SUPER || ((g.phold[x]&(BTN_A|BTN_B))==(BTN_A|BTN_B))){
        g.prage[x]=0; g.ai_cmd[x]=255; start_move(M_SUPER); g.pinv[x]=20; g.hitstop=14; return 1;
    }
    return 0;
}
static int try_attack(void){ int x=g.X,o=x^1;
    if(try_super()) return 1;
    if(g.ai_cmd[x]>=0 && g.ai_cmd[x]!=255){ int cmd=g.ai_cmd[x]; g.ai_cmd[x]=255;
        if(cmd==M_SUPER) return 0;
        if(cmd==M_WAVE && g.jact[x]) return 0;
        start_move(cmd); return 1;
    }
    { int fwd = g.pface[x]?(BTN_LEFT):(BTN_RIGHT);
      int back= g.pface[x]?(BTN_RIGHT):(BTN_LEFT);
      if(g.pnew[x]&BTN_A){
        if(g.down_t[x] && (g.phold[x]&fwd) && !g.jact[x]){ start_move(M_WAVE); return 1; }
        if(g.phold[x]&BTN_DOWN){ start_move(M_LOW); return 1; }
        if(g.phold[x]&fwd){ start_move(M_HEAVY); return 1; }
        start_move(M_LIGHT); return 1;
      }
      if(g.pnew[x]&BTN_B){
        if(g.down_t[x] && (g.phold[x]&back)){ start_move(M_RUSH); return 1; }
        if(g.phold[x]&BTN_DOWN){ start_move(M_SWEEP); return 1; }
        if(g.phold[x]&fwd){ if(absd(g.px[x],g.px[o])<28){ start_move(M_THROW); return 1; } }
        start_move(M_THRUST); return 1;
      }
    }
    return 0;
}
static void fire(void){ int x=g.X;
    g.jact[x]=1; g.jdir[x]=g.pface[x]; g.jx[x]= g.pface[x]? g.px[x]-18 : g.px[x]+18;
}

/* ---------------- states ---------------- */
static void fs_end(void){ int x=g.X;
    if(g.px[x]<MINX) g.px[x]=MINX;
    if(g.px[x]>MAXX) g.px[x]=MAXX;
    g.pnew[x]=0;
}
static void face_other(void){ int x=g.X,o=x^1; g.pface[x]= (g.px[o]>=g.px[x])?0:1; }

static void add_fx(int x,int y,int type);
static void ps2_poll(void);

static void step_fighter(void){
    int x=g.X,o=x^1;
    if(g.pinv[x]) g.pinv[x]--;
    if(g.tap_t[x]) g.tap_t[x]--;
    if(g.down_t[x]) g.down_t[x]--;
    if(g.phold[x]&BTN_DOWN) g.down_t[x]=18;
    switch(g.pstate[x]){
      case ST_FREE: {
        face_other();
        g.pcrouch[x]=0;
        if(g.phold[x]&BTN_DOWN) g.pcrouch[x]=1;
        if(try_attack()) break;
        if(g.phold[x]&BTN_UP){ g.pstate[x]=ST_JUMP; g.ptimer[x]=0; g.jused[x]=0; g.pvx[x]=0;
            if(g.phold[x]&BTN_RIGHT) g.pvx[x]=2; if(g.phold[x]&BTN_LEFT) g.pvx[x]=0xFE; break; }
        if(g.pcrouch[x]) break;
        if(g.pnew[x]&(BTN_LEFT|BTN_RIGHT)){
            int d=g.pnew[x]&(BTN_LEFT|BTN_RIGHT);
            int fwd=(g.pface[x]?(BTN_LEFT):(BTN_RIGHT)), back=fwd^3;
            if(d==g.tap_dir[x] && g.tap_t[x]){ g.tap_dir[x]=d; g.pstate[x]=ST_DASH; g.ptimer[x]=10;
                if(d&back) g.pinv[x]=8; break; }
            g.tap_dir[x]=d; g.tap_t[x]=12;
        }
        if(g.phold[x]&(BTN_LEFT|BTN_RIGHT)){
            int sp=(ddf_char_speed[g.pchar[x]]+g.psub[x]); g.psub[x]=sp&3; int step=sp>>2;
            if(g.phold[x]&BTN_RIGHT) g.px[x]+=step; else g.px[x]-=step;
        }
        break;
      }
      case ST_JUMP: {
        g.ptimer[x]++;
        if(g.ptimer[x]>=JUMPLEN){ g.pstate[x]=ST_FREE; g.ph[x]=0; break; }
        g.ph[x]=ddf_jumpArc[g.ptimer[x]];
        g.px[x]+=(int)(signed char)g.pvx[x];
        if((g.pnew[x]&(BTN_A|BTN_B)) && !g.jused[x]){ start_move(M_AIR); }
        break;
      }
      case ST_ATTACK: {
        if(g.ptimer[x]<4 && g.pmove[x]<M_AIR){ if(try_super()) break; }
        g.ptimer[x]++;
        if(g.pmove[x]==M_AIR){
            g.jused[x]++;
            if(g.ph[x]==0){ g.ph[x]=0; g.pstate[x]=ST_FREE; break; }
            g.px[x]+=(int)(signed char)g.pvx[x];
            { int nh=g.ph[x]-3; if(nh<0){ g.ph[x]=0; g.pstate[x]=ST_FREE; } else g.ph[x]=nh; }
            break;
        }
        { int y=g.mvoff[x];
          if(g.ptimer[x]==ddf_mv_start[y]){ if(g.pmove[x]==M_WAVE) fire(); }
          { int lunge=ddf_mv_lunge[y];
            if(lunge){
              if(g.ptimer[x] <= ddf_mv_start[y]+ddf_mv_active[y]){
                if(absd(g.px[x],g.px[o])>=26){ if(g.pface[x]) g.px[x]-=lunge; else g.px[x]+=lunge; }
              }
            }
          }
          if(g.ptimer[x] > ddf_mv_start[y]+ddf_mv_active[y]+ddf_mv_recover[y]){ g.pstate[x]=ST_FREE; }
        }
        break;
      }
      case ST_HIT:
      case ST_BLOCK: {
        g.px[x]+=(int)(signed char)g.pvx[x];
        if((g.frame&3)==0){ if(g.pvx[x]>0) g.pvx[x]--; else if(g.pvx[x]<0) g.pvx[x]++; }
        g.ptimer[x]--;
        if(g.ptimer[x]==0){ g.pstate[x]=ST_FREE; }
        break;
      }
      case ST_DOWN: {
        g.ph[x]=0;
        if(g.hp[x]==0){ g.pstate[x]=ST_DEAD; break; }
        g.ptimer[x]--;
        if(g.ptimer[x]==0){ g.pstate[x]=ST_FREE; g.pinv[x]=24; }
        break;
      }
      case ST_DASH: {
        if(g.tap_dir[x]&BTN_RIGHT) g.px[x]+=4; else g.px[x]-=4;
        if(try_attack()) break;
        g.ptimer[x]--;
        if(g.ptimer[x]==0) g.pstate[x]=ST_FREE;
        break;
      }
      case ST_FALL: {
        g.px[x]+=(int)(signed char)g.pvx[x];
        g.ptimer[x]++;
        if(g.ptimer[x]<16){ g.ph[x]+=2; }
        else { if(g.ph[x]>=4){ g.ph[x]-=4; } else { g.ph[x]=0; g.pstate[x]=ST_DOWN; g.ptimer[x]=40; g.shake=6; add_fx(g.px[x],206,5); } }
        break;
      }
      default: break;
    }
    fs_end();
}

static int can_block(int defx){
    int y=defx, x=y^1;
    if(g.pstate[y]!=ST_FREE && g.pstate[y]!=ST_BLOCK) return 0;
    { int back = (g.px[y]<g.px[x])?(BTN_LEFT):(BTN_RIGHT);
      return (g.phold[y]&back)?1:0; }
}
static int is_active(int fx){
    int y;
    if(g.pstate[fx]!=ST_ATTACK) return 0;
    y=g.mvoff[fx];
    if(g.ptimer[fx]<ddf_mv_start[y]) return 0;
    { int e=ddf_mv_start[y]+ddf_mv_active[y];
      if(g.ptimer[fx]>=e) return 0; }
    return 1;
}
static void check_hit(int att){
    int x=att, o=x^1, y, fl, reach;
    g.res[x]=0;
    if(!is_active(x)) return;
    if(g.phit[x]) return;
    y=g.mvoff[x]; fl=ddf_mv_flags[y];
    if(fl&F_PROJ) return;
    if(g.pinv[o]) return;
    if(!(g.pstate[o]<ST_DOWN || g.pstate[o]==ST_DASH)) return;
    if(!g.pface[x]){ if(g.px[o]+10 < g.px[x]) return; }
    else { if(g.px[x]+10 < g.px[o]) return; }
    reach=ddf_char_reach[g.pchar[x]]+ddf_mv_reach[y];
    if(dist() >= reach) return;
    if(fl&F_AIR){ if(g.ph[x]-g.ph[o] >= 40) return; }
    else {
        if(g.ph[o]>=28) return;
        if((fl&F_LOW) && g.ph[o]>=6) return;
        if((fl&F_HIGH) && g.pcrouch[o] && g.pstate[o]!=0) return;
    }
    if(fl&F_THROW){
        if(g.pstate[o]==ST_HIT||g.pstate[o]==ST_BLOCK||g.pstate[o]==ST_JUMP) return;
        g.res[x]=1; return;
    }
    if(can_block(o)){
        if((fl&F_LOW) && !(g.phold[o]&BTN_DOWN)){ g.res[x]=1; return; }
        if((fl&F_AIR) && (g.phold[o]&BTN_DOWN)){ g.res[x]=1; return; }
        g.res[x]=2; return;
    }
    g.res[x]=1;
}
static void apply_hit(int att){
    int x=att, o=x^1, y, fl, dmg, kb, fy;
    g.phit[x]++;
    y=g.mvoff[x]; fl=ddf_mv_flags[y];
    dmg=( (int)ddf_mv_dmg_adj[g.pchar[x]] + ddf_mv_dmg[y] );
    kb = (g.px[o]<g.px[x])?0xFD:0x03;
    if(g.res[x]==2){
        g.pstate[o]=ST_BLOCK; g.ptimer[o]=13; g.pvx[o]=(signed char)kb;
        g.hitstop=4;
        if((fl&F_HEAVY) && g.hp[o]>=3) g.hp[o]-=2;
        add_fx(g.px[o],180,1);
        return;
    }
    g.hp[o]=g.hp[o]-dmg; if(g.hp[o]<0) g.hp[o]=0;
    g.prage[o]=g.prage[o]+dmg; if(g.prage[o]>MAXRAGE) g.prage[o]=MAXRAGE;
    g.prage[x]=g.prage[x]+5; if(g.prage[x]>MAXRAGE) g.prage[x]=MAXRAGE;
    g.pvx[o]=(signed char)kb;
    g.hitstop=7; g.shake=6;
    if(fl&F_HEAVY){ g.hitstop=12; g.shake=12; }
    if(g.hp[o]==0 || g.ph[o]!=0 || (fl&F_KD)){ g.pstate[o]=ST_FALL; g.ptimer[o]=0; }
    else { g.pstate[o]=ST_HIT; g.ptimer[o]=17; if(fl&F_HEAVY) g.ptimer[o]=24; }
    fy=176-g.ph[o];
    add_fx(g.px[o],fy,2);
}

static void resolve_hits(void){
    if(is_active(0)&&is_active(1) && g.pmove[0]<M_SUPER && g.pmove[0]!=M_WAVE &&
       g.pmove[1]<M_SUPER && g.pmove[1]!=M_WAVE && dist()<52){
        int x;
        for(x=0;x<2;x++){ g.pstate[x]=ST_BLOCK; g.ptimer[x]=18;
            g.pvx[x]= g.pface[x]?0x03:0xFD; g.ph[x]=0; }
        g.hitstop=12; g.shake=8; add_fx(((g.px[0]+g.px[1])>>1),176,1); return;
    }
    check_hit(0); check_hit(1);
    { int x; for(x=1;x>=0;x--){ if(g.res[x]) apply_hit(x); } }
}

static void push_apart(void){
    if(g.ph[0]>=30||g.ph[1]>=30) return;
    if(g.pstate[0]==ST_DOWN||g.pstate[1]==ST_DOWN) return;
    if(g.px[0]<g.px[1]){
        if(g.px[1]-g.px[0] >= 26) return;
        if(g.px[0]>=MINX+2) g.px[0]-=2;
        if(g.px[1]<MAXX-1) g.px[1]+=2;
    } else {
        if(g.px[0]-g.px[1] >= 26) return;
        if(g.px[1]>=MINX+2) g.px[1]-=2;
        if(g.px[0]<MAXX-1) g.px[0]+=2;
    }
}

static void add_fx(int x,int y,int type){
    int i;
    for(i=0;i<3;i++){ if(g.fx_t[i]==0){ g.fx_x[i]=x; g.fx_y[i]=y; g.fx_type[i]=type; g.fx_t[i]=12; return; } }
}
static void step_fx(void){ int i; for(i=0;i<3;i++){ if(g.fx_t[i]) g.fx_t[i]--; } }

static void step_projectiles(void){
    int x;
    for(x=1;x>=0;x--){
        int y, spd, nx, dmg, kb;
        if(!g.jact[x]) continue;
        y=x^1;
        spd=ddf_char_pspd[g.pchar[x]];
        if(!g.jdir[x]){ nx=g.jx[x]+spd; if(nx>247){ g.jact[x]=0; continue; } g.jx[x]=nx; }
        else { nx=g.jx[x]-spd; if(nx<8){ g.jact[x]=0; continue; } g.jx[x]=nx; }
        if(g.jact[y] && absd(g.jx[x],g.jx[y])<14){ g.jact[y]=0; add_fx(g.jx[x],176,1); g.jact[x]=0; continue; }
        if(g.pinv[y]) continue;
        if(g.ph[y]>=30) continue;
        if(g.pstate[y]==ST_DOWN||g.pstate[y]==ST_FALL||g.pstate[y]==ST_DEAD) continue;
        if(absd(g.jx[x],g.px[y])>=14) continue;
        kb = g.jdir[x]?0xFD:0x03;
        if(can_block(y)){ g.pstate[y]=ST_BLOCK; g.ptimer[y]=14; if(g.hp[y]>=3) g.hp[y]-=2; g.jact[x]=0; continue; }
        dmg=( (int)ddf_mv_dmg_adj[g.pchar[x]] + 11 );
        g.hp[y]=g.hp[y]-dmg; if(g.hp[y]<0) g.hp[y]=0;
        g.prage[y]=g.prage[y]+dmg; if(g.prage[y]>MAXRAGE) g.prage[y]=MAXRAGE;
        g.pvx[y]=(signed char)kb; g.hitstop=7; g.shake=6;
        if(g.hp[y]==0||g.ph[y]!=0){ g.pstate[y]=ST_FALL; g.ptimer[y]=0; } else { g.pstate[y]=ST_HIT; g.ptimer[y]=17; }
        add_fx(g.px[y],176-g.ph[y],2);
        g.jact[x]=0;
    }
}

/* ---------------- AI ---------------- */
static int ai_think(int x){
    int o=x^1, lvl, r, toward, away, d, p, c;
    if(g.ai_t[x]){ g.ai_t[x]--; return g.ai_pad[x]; }
    g.ai_cmd[x]=255;
    lvl=g.level; r=rnd();
    g.ai_t[x]=((r & ddf_ai_jitter[lvl]) + ddf_ai_delay[lvl]);
    toward = (g.px[o]>=g.px[x])?BTN_RIGHT:BTN_LEFT;
    away = toward^3;
    d = absd(g.px[x],g.px[o]) - ((int)(signed char)ddf_char_reach[g.pchar[x]]);
    if(g.jact[o]){
        if(absd(g.jx[o],g.px[x])<90){
            r=rnd();
            if(r>=ddf_ai_guard[lvl]){
                if(r<70){ p=BTN_UP|toward; g.ai_pad[x]=p; return p; }
                g.ai_pad[x]=away; return away;
            }
        }
    }
    if(g.pstate[o]==ST_ATTACK && d<60){
        r=rnd();
        if(r < ddf_ai_guard[lvl]){
            int y=g.mvoff[o];
            if(g.pmove[o]==M_THROW){ g.ai_pad[x]=BTN_UP; return BTN_UP; }
            p= (ddf_mv_flags[y]&F_LOW)?BTN_DOWN:0;
            p|=away; g.ai_pad[x]=p; return p;
        }
    }
    if(g.prage[x]>=MAXRAGE && d<90){ g.ai_cmd[x]=M_SUPER; g.ai_pad[x]=0; return 0; }
    if(g.pstate[o]==ST_DOWN){ if(d<48) { g.ai_pad[x]=away; return away; } g.ai_pad[x]=toward; return toward; }
    if(d>=100){
        r=rnd()&15;
        if(r>=5){ g.ai_pad[x]=toward; return toward; }
        g.ai_cmd[x]=M_WAVE; g.ai_pad[x]=0; return 0;
    }
    if(d>=50){
        r=rnd()&15;
        if(r<6){ g.ai_pad[x]=toward; return toward; }
        if(r<8){ g.ai_cmd[x]=M_THRUST; g.ai_pad[x]=0; return 0; }
        if(r<10){ g.ai_cmd[x]=M_RUSH; g.ai_pad[x]=0; return 0; }
        if(r<12){ p=BTN_UP|toward; g.ai_pad[x]=p; return p; }
        if(r<14){ g.ai_pad[x]=0; return 0; }
        g.ai_pad[x]=away; return away;
    }
    r=rnd()&15;
    if(d<26 && (r&15)<4){ g.ai_cmd[x]=M_THROW; g.ai_pad[x]=0; return 0; }
    c=ddf_close_tbl[r];
    if(c==0xFF){ g.ai_pad[x]=away; return away; }
    g.ai_cmd[x]=c; g.ai_pad[x]=0; return 0;
}

/* ---------------- poses ---------------- */
static int threatened(int x){
    int o=x^1;
    if(g.pstate[o]!=ST_ATTACK) return 0;
    if(dist()>=70) return 0;
    return can_block(x);
}
static const int walk_cycle[4]={1,0,2,0};
static void update_poses(void){
    int x;
    for(x=1;x>=0;x--){
        int st=g.pstate[x];
        if(st==ST_ATTACK){
            int y=g.mvoff[x];
            if(g.ptimer[x]<ddf_mv_start[y]) g.ppose[x]=ddf_mv_pose0[y];
            else if(g.ptimer[x] < ddf_mv_start[y]+ddf_mv_active[y]+4) g.ppose[x]=ddf_mv_pose1[y];
            else g.ppose[x]=ddf_mv_pose2[y];
        } else if(st==ST_FREE){
            if(g.pcrouch[x]){ g.ppose[x]= threatened(x)?10:3; }
            else if(g.phold[x]&(BTN_LEFT|BTN_RIGHT)){ g.ppose[x]= threatened(x)?9:walk_cycle[((g.frame>>3)&3)]; }
            else { g.ppose[x]= (g.frame&32)?16:0; }
        } else {
            const int sp[10]={0,4,0,11,9,12,14,11,13,12};
            int v=sp[st];
            if(st==ST_BLOCK && g.pcrouch[x]) v=10;
            g.ppose[x]=v;
        }
    }
}

/* ---------------- scenes ---------------- */
static void goto_title(void){ g.gstate=G_TITLE; g.paused=0; g.demo=0; g.idle_t=0; g.round=0; scene=0; }
static void reset_fighters(void){
    int x;
    for(x=1;x>=0;x--){
        g.hp[x]=MAXHP; g.prage[x]=0; g.ph[x]=0; g.pstate[x]=ST_FREE; g.ptimer[x]=0;
        g.ppose[x]=0; g.phit[x]=0; g.pinv[x]=0; g.tap_t[x]=0; g.down_t[x]=0;
        g.ai_t[x]=0; g.ai_pad[x]=0; g.jact[x]=0; g.pcrouch[x]=0; g.phold[x]=0;
        g.pnew[x]=0; g.pvx[x]=0; g.ai_cmd[x]=255; g.pface[x]=x; g.psub[x]=0; g.jused[x]=0;
    }
    g.px[0]=72; g.px[1]=184; g.hitstop=0; g.paused=0;
    g.fx_t[0]=g.fx_t[1]=g.fx_t[2]=0;
}
static void goto_select(void){ g.gstate=G_SELECT; g.round=0; g.demo=0; reset_fighters(); scene=1; }
static void new_round(void){
    reset_fighters(); g.clock=99; g.clock_sub=0; g.gstate=G_INTRO; g.gtimer=110;
    g.msg[0]=0; scene=2;
}
static void new_match(void){ g.pwins[0]=0; g.pwins[1]=0; g.round=0; new_round(); }
static void queue_msg(int id){ int i=0; const char*s=ddf_messages[id]; while(s[i]&&i<23){ g.msg[i]=s[i]; i++; } g.msg[i]=0; }

static void demo_exit(void){ if(g.demo && (g.padnew[0]&(BTN_START|BTN_A))) goto_title(); }

static void st_title(void){
    if(g.padnew[0]&(BTN_DOWN|BTN_SEL)){ g.mode++; g.idle_t=0; }
    if(g.padnew[0]&BTN_UP){ g.mode--; }
    if(g.mode<0) g.mode=2; if(g.mode>=3) g.mode=0;
    g.idle_t++;
    if(g.padnew[0]&(BTN_START|BTN_A)){ goto_select(); return; }
    if((g.idle_t>>8)>=3){ g.demo=1; g.mode=2; g.pchar[0]=rnd()&3; g.pchar[1]=rnd()&3; new_match(); }
}
static void st_select(void){
    if(g.padnew[0]&BTN_B){ goto_title(); return; }
    if(g.mode!=1){
        if(g.padnew[0]&(BTN_LEFT|BTN_RIGHT)){ g.pchar[0]=(g.pchar[0]+((g.padnew[0]&BTN_LEFT)?3:1))&3; }
        if(g.padnew[1]&(BTN_LEFT|BTN_RIGHT)){ g.pchar[1]=(g.pchar[1]+((g.padnew[1]&BTN_LEFT)?3:1))&3; }
        if(g.padnew[0]&BTN_UP){ g.pchar[0]^=2; }
        if(g.padnew[1]&BTN_UP){ g.pchar[1]^=2; }
        if(g.padnew[0]&BTN_DOWN){ g.pchar[0]^=2; }
        if(g.padnew[1]&BTN_DOWN){ g.pchar[1]^=2; }
    } else {
        if(g.padnew[0]&(BTN_LEFT|BTN_RIGHT)){ g.pchar[0]=(g.pchar[0]+((g.padnew[0]&BTN_LEFT)?3:1))&3; }
        if(g.padnew[1]&(BTN_LEFT|BTN_RIGHT)){ g.pchar[1]=(g.pchar[1]+((g.padnew[1]&BTN_LEFT)?3:1))&3; }
        if(g.padnew[0]&BTN_UP){ g.pchar[1]^=2; }
        if(g.padnew[0]&BTN_DOWN){ g.pchar[1]^=2; }
    }
    if(g.padnew[0]&BTN_SEL){ g.level++; if(g.level>=3) g.level=0; }
    if((g.padnew[0]|g.padnew[1])&(BTN_START|BTN_A)){ new_match(); return; }
}
static void gather_input(void);
static void step_world(void);
static void update_poses(void);
static void st_intro(void){
    int t;
    g.gtimer--;
    t=g.gtimer;
    if(t<50){
        if(t==49){ queue_msg(9); }
        else if(t==10){ g.msg[0]=0; g.gstate=G_FIGHT; }
    } else {
        if(t==105){ queue_msg(4+g.round); }
        else if(t==50){ g.msg[0]=0; }
    }
    update_poses(); demo_exit();
}
static void st_fight(void){
    int ko=0, msgid=-1;
    demo_exit();
    if(g.gstate!=G_FIGHT) return;
    if(((g.padnew[0]|g.padnew[1])&BTN_START) && !g.demo){ g.paused^=1; if(g.paused) queue_msg(13); else g.msg[0]=0; }
    if(g.paused){ if(g.padnew[0]&BTN_SEL) goto_title(); return; }
    gather_input(); step_world();
    g.clock_sub++; if(g.clock_sub>=60){ g.clock_sub=0; g.clock--; }
    if(g.hp[0]==0||g.hp[1]==0){ ko=1; msgid=10; }
    else if(g.clock==0){ msgid=11; }
    if(msgid>=0){ queue_msg(msgid); g.gstate=G_KO; g.gtimer=210; if(ko) g.shake=20; }
}
static void st_ko(void){
    int t;
    g.gtimer--;
    t=g.gtimer;
    if(t<120) step_fx();
    if(t==120){
        if(g.hp[0]==g.hp[1]){ queue_msg(12); }
        else {
            int w=(g.hp[0]>g.hp[1])?0:1;
            int i=0; const char*nm=ddf_names[g.pchar[w]];
            g.pwins[w]++; g.pstate[w]=ST_WIN; g.ph[w]=0; g.jact[0]=0; g.jact[1]=0;
            update_poses();
            g.msg[i++]=' '; g.msg[i++]=' ';
            while(nm[i-2]&&i<20){ g.msg[i]=nm[i-2]; i++; }
            g.msg[i++]=' '; g.msg[i++]='W'; g.msg[i++]='I'; g.msg[i++]='N'; g.msg[i++]='S'; g.msg[i]=0;
        }
    } else if(t<120){
        if(g.ph[0]||g.ph[1]) step_world();
        if(t==0){
            g.round++;
            if(g.pwins[0]>=2||g.pwins[1]>=2||g.round>=5){ g.gstate=G_MATCH; g.gtimer=240; queue_msg(14); }
            else new_round();
        }
    } else {
        if(t&1){ } else { g.phold[0]=g.phold[1]=0; g.pnew[0]=g.pnew[1]=0; step_world(); }
        demo_exit();
    }
}
static void st_match(void){
    if(g.gtimer){ g.gtimer--; }
    if(g.demo){ if(g.gtimer==0) goto_title(); return; }
    if((g.padnew[0]|g.padnew[1])&(BTN_START|BTN_A)){ goto_select(); return; }
    if(g.padnew[0]&BTN_SEL){ goto_title(); return; }
    if(g.mode==2 && g.gtimer==0){ new_match(); }
}
static void gather_input(void){
    int x;
    for(x=1;x>=0;x--){
        int isCpu = (g.mode==2) || (g.mode==0 && x==1);
        int ctrl, changed;
        if(isCpu) ctrl=ai_think(x);
        else { g.ai_cmd[x]=255; ctrl=g.pad[x]; }
        changed=ctrl ^ g.phold[x]; g.phold[x]=ctrl;
        g.pnew[x]=g.pnew[x] | (changed & ctrl);
    }
}
static void step_world(void){
    int x;
    if(g.hitstop){ g.hitstop--; step_fx(); return; }
    for(x=1;x>=0;x--){ g.o=x^1; g.X=x; step_fighter(); }
    push_apart(); resolve_hits(); step_projectiles(); step_fx(); update_poses();
}

/* ---------------- rendering ---------------- */
static int chrColor(int ci){ return ddf_nesMap[ci&63]; }

static void loadSprPal(void){
    int p,k;
    for(p=0;p<4;p++) for(k=0;k<4;k++) sprPal[p][k]=(unsigned char)ddf_nesMap[ddf_sprPals[p*4+k]&63];
}
static int hairColor(int x){ int h=ddf_char_hair[g.pchar[x]]; if(g.prage[x]>=MAXRAGE && (g.frame&8)) h=0x26; return ddf_nesMap[h&63]; }
static void loadSpriteHair(void){
    int p,k,x;
    for(p=0;p<4;p++) for(k=0;k<4;k++) sprPal[p][k]=(unsigned char)ddf_nesMap[ddf_sprPals[p*4+k]&63];
    for(x=1;x>=0;x--){ int hp=ddf_char_headpal[g.pchar[x]]; sprPal[hp][2]=(unsigned char)hairColor(x); }
}

static const unsigned char* stagePal0(void){
    static unsigned char sp0[4];
    int base=g.pchar[1]*16;
    sp0[0]=(unsigned char)chrColor(ddf_bgPals[base]);
    sp0[1]=(unsigned char)chrColor(ddf_bgPals[base+1]);
    sp0[2]=(unsigned char)chrColor(ddf_bgPals[base+2]);
    sp0[3]=(unsigned char)chrColor(ddf_bgPals[base+3]);
    return sp0;
}

static void drawTileLine(int tile,int wx,int wy,const unsigned char* pal){
    int sub, cb, p0, p1, bx, x;
    if(curLine<wy||curLine>=wy+8) return;
    sub=curLine-wy;
    cb=(256+tile)*16+sub;
    p0=CHR[cb]; p1=CHR[cb+8];
    bx=WX+g.shx+wx;
    for(x=0;x<8;x++){
        int v=((p0>>(7-x))&1)|(((p1>>(7-x))&1)<<1);
        int sx=bx+x;
        if(sx>=0&&sx<SW) linebuf[sx]=pal[v];
    }
}
static void drawTextLine(const char* str,int wx,int wy,const unsigned char* pal){
    int i;
    for(i=0;str[i];i++){
        int ch=(unsigned char)str[i];
        int tile=(ch<128)?ddf_charmap[ch]:0;
        if(tile) drawTileLine(tile, wx+i*8, wy, pal);
    }
}
static void sprTileLine(int tile,int x,int y,int palidx,int hf,int vf){
    int ry, vrow, cb, p0, p1, rx, base;
    if(curLine<y||curLine>=y+8) return;
    ry=curLine-y;
    vrow=vf?(7-ry):ry;
    cb=tile*16+vrow;
    p0=CHR[cb]; p1=CHR[cb+8];
    base=WX+g.shx+x;
    for(rx=0;rx<8;rx++){
        int scx=hf?(7-rx):rx;
        int v=((p0>>(7-scx))&1)|(((p1>>(7-scx))&1)<<1);
        if(v){ int sx=base+rx; if(sx>=0&&sx<SW) linebuf[sx]=sprPal[palidx][v]; }
    }
}
static void emit(int ox,int oy,int face,int dy,int tile,int attr,int dx){
    int x=dx, a=attr;
    if(face){ a^=0x40; x=-dx-8; }
    sprTileLine(tile, ox+x, oy+dy, a&3, (a&0x40)?1:0, (a&0x80)?1:0);
}
static void emitAbs(int tile,int x,int y,int attr,int pal){
    int a=(attr)|(pal&3);
    sprTileLine(tile, x, y, a&3, (a&0x40)?1:0, (a&0x80)?1:0);
}
static void drawMeta(const signed short (*meta)[4],int len,int ox,int oy,int face){
    int i;
    for(i=0;i<len;i++) emit(ox,oy,face,meta[i][0],meta[i][1],meta[i][2],meta[i][3]);
}

static void barTiles(int value,int n,const unsigned char* bars,unsigned char* out){
    int i,v=value;
    for(i=0;i<n;i++){ if(v>=8){ out[i]=bars[8]; v-=8; } else { out[i]=bars[v]; v=0; } }
}

static void drawHUD(void){
    /* HUD only occupies rows 16..39 (names/bars/clock/wins) and 64..71 (msg) */
    if(!((curLine>=16&&curLine<40)||(curLine>=64&&curLine<72))) return;
    const unsigned char* pal=stagePal0();
    const unsigned char p0[4]={0,0,0,7};
    unsigned char hb0[12],hb1[12],rb0[8],rb1[8];
    char tb[3];
    int i, d1=0, t, w0,w1,w2,w3;
    drawTextLine(ddf_names[g.pchar[0]], 2*8, 2*8, p0);
    drawTextLine(ddf_names[g.pchar[1]], 22*8, 2*8, p0);
    barTiles(g.hp[0],12,ddf_barTiles,hb0); barTiles(g.hp[1],12,ddf_barTiles,hb1);
    barTiles(g.prage[0],8,ddf_rbarTiles,rb0); barTiles(g.prage[1],8,ddf_rbarTiles,rb1);
    for(i=0;i<12;i++){ drawTileLine(hb0[i],(2+i)*8,3*8,pal); drawTileLine(hb1[i],(18+i)*8,3*8,pal); }
    for(i=0;i<8;i++){ drawTileLine(rb0[i],(2+i)*8,4*8,pal); drawTileLine(rb1[i],(18+i)*8,4*8,pal); }
    w0=(g.pwins[0]>=1?WINMARK:0); w1=(g.pwins[0]>=2?WINMARK:0);
    w2=(g.pwins[1]>=1?WINMARK:0); w3=(g.pwins[1]>=2?WINMARK:0);
    if(w0) drawTileLine(w0,11*8,4*8,pal); if(w1) drawTileLine(w1,12*8,4*8,pal);
    if(w2) drawTileLine(w2,19*8,4*8,pal); if(w3) drawTileLine(w3,20*8,4*8,pal);
    t=g.clock; while(t>=10){ t-=10; d1++; }
    tb[0]=(char)('0'+d1); tb[1]=0; drawTextLine(tb,15*8,3*8,p0);
    tb[0]=(char)('0'+t); drawTextLine(tb,16*8,3*8,p0);
    if(g.msg[0]) drawTextLine(g.msg,8*8,8*8,p0);
}

static void draw_fighter(int xi){
    int ox,oy,face;
    if(g.pinv[xi] && (g.frame&2)) return;
    ox=g.px[xi]; oy=212-g.ph[xi]; face=g.pface[xi];
    drawMeta(&ddf_bodies[g.pchar[xi]*17+g.ppose[xi]][0], 10, ox, oy, face);
}
static void draw_all(void){
    int x, xi, first;
    for(x=2;x>=0;x--){ if(!g.fx_t[x]) continue;
        drawMeta(&ddf_fx[g.fx_type[x]][0], ddf_fx_len[g.fx_type[x]], g.fx_x[x], g.fx_y[x], (g.frame>>2)&1); }
    for(xi=1;xi>=0;xi--){
        if(is_active(xi) && g.pmove[xi]!=M_WAVE && g.pmove[xi]!=M_THROW){
            int oy=212-26-g.ph[xi];
            int ox;
            if(g.pmove[xi]>=M_LOW && g.pmove[xi]<M_AIR) oy+=15;
            ox=g.px[xi] + (g.pface[xi]?-20:20);
            drawMeta(&ddf_fx[0][0], ddf_fx_len[0], ox, oy, g.pface[xi]);
        }
        if(g.jact[xi]) drawMeta(&ddf_fx[ddf_char_pgfx[g.pchar[xi]]][0], ddf_fx_len[ddf_char_pgfx[g.pchar[xi]]], g.jx[xi], 212-28, g.jdir[xi]);
    }
    first=g.frame&1;
    draw_fighter(first); draw_fighter(first^1);
}
static void draw_select_sprites(void){
    int xi;
    for(xi=1;xi>=0;xi--){
        int ch=g.pchar[xi];
        int ox=ddf_curX[ch], oy=ddf_curY[ch]-1;
        int tile=(xi==0)?DIGIT1:DIGIT2;
        int dx=(xi==0)?0:48;
        emitAbs(tile, ox+dx, oy+248, 0, xi);
        if((((xi*16)^g.frame)&16)){
            const int cdx[4]={254,50,254,50}, cdy[4]={254,254,50,50}, ca[4]={0,0x40,0x80,0xC0};
            int k;
            for(k=3;k>=0;k--){
                int sx=ox+(int)(signed char)cdx[k];
                int sy=oy+(int)(signed char)cdy[k];
                emitAbs(CORNER, sx, sy, ca[k], xi);
            }
        }
    }
}
static void draw_title_sprites(void){ drawMeta(&ddf_fx[6][0], ddf_fx_len[6], 72, g.mode*16+148, 0); }

/* per-scene background palette lookup: bgLUT[p*4+v] -> final colour index.
 * The background is static per scene, so it is decoded ONCE into a packed
 * 2bpp buffer (bgpack) and each frame is only re-expanded through bgLUT. */
static unsigned char bgLUT[16];
static unsigned char bgpack[SH][64];           /* 256 px/row, 2 bits each */
static int bgpackScene=-1, bgpackPchar=-1;

static void buildBgLUT(void){
    int p,v;
    for(p=0;p<4;p++){
        const unsigned char* pr;
        if(scene==0) pr=(p==0)?ddf_titlePal:(ddf_bgPals+p*4);
        else if(scene==1) pr=ddf_selectPals+p*4;
        else pr=ddf_bgPals+g.pchar[1]*16+p*4;
        for(v=0;v<4;v++) bgLUT[p*4+v]=(unsigned char)ddf_nesMap[pr[v]&63];
    }
}
/* decode every tile of the current scene into packed 2bpp form (once) */
static void buildBgPack(void){
    int y,c;
    const unsigned char* nt; int bankbase;
    for(y=0;y<SH;y++){
        int r=y>>3, sub=y&7, ra=r*32;
        unsigned char* out=bgpack[y];
        if(scene==0){ nt=ddf_ntTitle; bankbase=256; }
        else if(scene==1){ nt=ddf_ntSelect; bankbase=(r<11)?0:256; }
        else { nt=(g.pchar[1]==0?ddf_ntStage0:(g.pchar[1]==1?ddf_ntStage1:(g.pchar[1]==2?ddf_ntStage2:ddf_ntStage3))); bankbase=256; }
        for(c=0;c<32;c++){
            int tile=nt[ra+c];
            const unsigned char* chr=CHR+(bankbase+tile)*16+sub;
            unsigned b0=chr[0], b1=chr[8];
            out[c*2]  =(unsigned char)( ((b0>>7)&1)|(((b1>>7)&1)<<1)|(((b0>>6)&1)<<2)|(((b1>>6)&1)<<3)
                                       |(((b0>>5)&1)<<4)|(((b1>>5)&1)<<5)|(((b0>>4)&1)<<6)|(((b1>>4)&1)<<7) );
            out[c*2+1]=(unsigned char)( ((b0>>3)&1)|(((b1>>3)&1)<<1)|(((b0>>2)&1)<<2)|(((b1>>2)&1)<<3)
                                       |(((b0>>1)&1)<<4)|(((b1>>1)&1)<<5)|((b0&1)<<6)|((b1&1)<<7) );
        }
    }
}
/* background scanline: expand the packed 2bpp row through the palette LUT.
 * The background is always fully on-screen (WX=32, 256 wide), no bounds test. */
static void bgLine(int y){
    int r=y>>3, c;
    const unsigned char* nt;
    unsigned char* dst;
    const unsigned char* pk=bgpack[y];
    if(scene==0) nt=ddf_ntTitle;
    else if(scene==1) nt=ddf_ntSelect;
    else nt=(g.pchar[1]==0?ddf_ntStage0:(g.pchar[1]==1?ddf_ntStage1:(g.pchar[1]==2?ddf_ntStage2:ddf_ntStage3)));
    dst=linebuf+(WX+g.shx);
    for(c=0;c<32;c++){
        int ab=nt[960+((r>>2)*8)+(c>>2)];
        int p=(ab>>(((r&2)<<1)|(c&2)))&3;
        const unsigned char* lut=bgLUT+p*4;
        unsigned w0=pk[c*2], w1=pk[c*2+1];
        dst[0]=lut[w0&3]; dst[1]=lut[(w0>>2)&3]; dst[2]=lut[(w0>>4)&3]; dst[3]=lut[(w0>>6)&3];
        dst[4]=lut[w1&3]; dst[5]=lut[(w1>>2)&3]; dst[6]=lut[(w1>>4)&3]; dst[7]=lut[(w1>>6)&3];
        dst+=8;
    }
}

/* ---------------- PS/2 keyboard ---------------- */
static int ps2_state=0, ps2_bit=0, ps2_lastclk=1, ps2_shift=0, ps2_break=0, ps2_ext=0;
static unsigned char ps2_byte;

static void key_event(int ext,int brk,int code){
    int pl=-1, mask=0;
    /* player 1 */
    if(ext){
        if(code==0x6B){ pl=0; mask=BTN_LEFT; }
        else if(code==0x74){ pl=0; mask=BTN_RIGHT; }
        else if(code==0x75){ pl=0; mask=BTN_UP; }
        else if(code==0x72){ pl=0; mask=BTN_DOWN; }
    }
    if(pl<0 && !ext){
        if(code==0x1A){ pl=0; mask=BTN_A; }
        else if(code==0x22){ pl=0; mask=BTN_B; }
        else if(code==0x5A){ pl=0; mask=BTN_START; }
        else if(code==0x12||code==0x59){ pl=0; mask=BTN_SEL; }
        /* player 2 (letter keys, unshifted) */
        else if(code==0x1D){ pl=1; mask=BTN_UP; }
        else if(code==0x1B){ pl=1; mask=BTN_DOWN; }
        else if(code==0x1C){ pl=1; mask=BTN_LEFT; }
        else if(code==0x23){ pl=1; mask=BTN_RIGHT; }
        else if(code==0x3C){ pl=1; mask=BTN_A; }
        else if(code==0x44){ pl=1; mask=BTN_B; }
        else if(code==0x4D){ pl=1; mask=BTN_START; }
        else if(code==0x33){ pl=1; mask=BTN_SEL; }
    }
    if(pl<0) return;
    if(brk) held[pl]&=~mask;
    else { held[pl]|=mask; latch[pl]|=mask; }
}
static void ps2_decode(unsigned char sc){
    if(sc==0xE0){ ps2_ext=1; return; }
    if(sc==0xF0){ ps2_break=1; return; }
    if(sc==0x12){ ps2_shift=!ps2_break; }
    { int ext=ps2_ext, brk=ps2_break; ps2_ext=0; ps2_break=0;
      key_event(ext,brk,sc); }
}
static void ps2_poll(void){
    unsigned gp=GPIO_IN;
    int clk=gp&1, data=(gp>>2)&1;
    int fall=(ps2_lastclk==1 && clk==0);
    ps2_lastclk=clk;
    if(!fall) return;
    switch(ps2_state){
      case 0: if(data==0){ ps2_state=1; ps2_bit=0; ps2_byte=0; } break;
      case 1: if(data) ps2_byte|=(unsigned char)(1<<ps2_bit); ps2_bit++;
              if(ps2_bit==8) ps2_state=2; break;
      case 2: ps2_state=3; break;
      default: { unsigned char b=ps2_byte; ps2_state=0; ps2_decode(b); } break;
    }
}

/* ---------------- frame driver ---------------- */
static void initState(void){
    int i;
    g.gstate=G_TITLE; g.gtimer=0; g.mode=0; g.level=1; g.paused=0; g.demo=0; g.idle_t=0; g.round=0;
    g.clock=99; g.clock_sub=0; g.hitstop=0; g.o=1; g.shake=0; g.rng=0xA71D; g.frame=0; g.shx=0;
    g.pchar[0]=0; g.pchar[1]=1; g.px[0]=72; g.px[1]=184; g.ph[0]=0; g.ph[1]=0;
    g.pface[0]=0; g.pface[1]=1; g.hp[0]=MAXHP; g.hp[1]=MAXHP;
    for(i=0;i<2;i++){ g.pstate[i]=0; g.ptimer[i]=0; g.pmove[i]=0; g.mvoff[i]=0; g.phit[i]=0;
        g.prage[i]=0; g.pwins[i]=0; g.pvx[i]=0; g.psub[i]=0; g.ppose[i]=0; g.phold[i]=0;
        g.pnew[i]=0; g.pcrouch[i]=0; g.pinv[i]=0; g.tap_dir[i]=0; g.tap_t[i]=0; g.down_t[i]=0;
        g.jused[i]=0; g.ai_t[i]=0; g.ai_pad[i]=0; g.ai_cmd[i]=255; g.res[i]=0; g.jact[i]=0;
        g.jx[i]=0; g.jdir[i]=0; g.pad[i]=0; g.padprev[i]=0; g.padnew[i]=0; g.control[i]=0; }
    for(i=0;i<3;i++){ g.fx_type[i]=0; g.fx_x[i]=0; g.fx_y[i]=0; g.fx_t[i]=0; }
    g.msg[0]=0;
    held[0]=held[1]=latch[0]=latch[1]=0;
    scene=0;
}
static void gameFrame(void){
    g.frame=(g.frame+1)&0xFFFF;
    readPads();
    rnd();
    switch(g.gstate){
      case G_TITLE: st_title(); break;
      case G_SELECT: st_select(); break;
      case G_INTRO: st_intro(); break;
      case G_FIGHT: st_fight(); break;
      case G_KO: st_ko(); break;
      case G_MATCH: st_match(); break;
    }
    if(g.shake) g.shake--;
}

/* ---------------- VGA scan-out (timer ISR) ---------------- */
#define FRC1_LOAD  (*(volatile unsigned*)0x60000600)
#define FRC1_CTRL  (*(volatile unsigned*)0x60000608)
#define FRC1_INT   (*(volatile unsigned*)0x6000060C)
#define LINE_CYCLES 5120u        /* 32 us at 160 MHz */
#define LINES 525

static inline unsigned rd_ccount(void){ unsigned c; __asm__ volatile("rsr.ccount %0":"=a"(c)); return c; }
static inline void wait_cycles(unsigned n){ unsigned t=rd_ccount(); while((unsigned)(rd_ccount()-t)<n); }

/* hold each output pixel for ~2 monitor pixel-clocks (12.7 cyc @160 MHz) so the
 * 320-wide framebuffer fills the 640-wide active window (pixel doubling). */
#define PACE __asm__ volatile("nop;nop;nop;nop;nop;nop;nop;nop;nop")

void isr_body(void){
    FRC1_INT = 1;                                 /* clear FRC1 interrupt */
    ps2_poll();                                   /* sample PS/2 every scanline */
    int l = vline;
    if(l==490) GPIO_W1TC=(1u<<PIN_VS);            /* VSYNC negative pulse */
    else if(l==492) GPIO_W1TS=(1u<<PIN_VS);
    GPIO_W1TC=(1u<<PIN_HS);                       /* HSYNC low */
    wait_cycles(160);                             /* ~1us sync width */
    GPIO_W1TS=(1u<<PIN_HS);                       /* HSYNC high */
    if(l<OH){
        const unsigned char *p=vga_fb[l>>1];      /* line doubling: 240 -> 480 */
        int x=0;
        while(x<SW){                              /* paced push: 320 px -> 640 cols */
            unsigned a=p[x],b=p[x+1],c=p[x+2],d=p[x+3]; x+=4;
            GPIO_OUT=SYNC_HI|(a<<PIN_R); PACE;
            GPIO_OUT=SYNC_HI|(b<<PIN_R); PACE;
            GPIO_OUT=SYNC_HI|(c<<PIN_R); PACE;
            GPIO_OUT=SYNC_HI|(d<<PIN_R); PACE;
        }
        GPIO_OUT=SYNC_HI;
    }
    vline = (l+1<LINES) ? l+1 : 0;
}

int main(void){
    int x, y;
    GPIO_EN=(1u<<PIN_R)|(1u<<PIN_G)|(1u<<PIN_B)|(1u<<PIN_HS)|(1u<<PIN_VS);
    GPIO_OUT=SYNC_HI;
    initState();

    /* install level-1 interrupt vector and start the scanline timer */
    __asm__ volatile("wsr.vecbase %0" : : "a"(_vectors));
    __asm__ volatile("wsr.ps %0" : : "a"(0));            /* INTLEVEL=0, EXCM=0 */
    FRC1_LOAD=LINE_CYCLES;
    FRC1_CTRL=0x40u|0x80u;                               /* div=1(/1), auto-reload, enable */
    vline=0;
    __asm__ volatile("wsr.intenable %0" : : "a"(1u));    /* enable CPU IRQ line 0 */

    for(;;){
        gameFrame();                                 /* compute game in the foreground */
        loadSprPal();
        if(scene==2 && g.gstate!=G_TITLE) loadSpriteHair();
        g.shx = g.shake? ((g.shake&2)?2:0) : 0;

        if(scene!=bgpackScene || g.pchar[1]!=bgpackPchar){
            buildBgLUT(); buildBgPack(); bgpackScene=scene; bgpackPchar=g.pchar[1];
        }
        for(y=0;y<SH;y++){                           /* render whole frame into fb */
            curLine=y;
            linebuf=vga_fb[y];
            ps2_poll(); ps2_poll();
            /* only the side borders need clearing (bg covers x=32..289) */
            for(x=0;x<=35;x++) linebuf[x]=0;
            for(x=286;x<SW;x++) linebuf[x]=0;
            bgLine(y);
            if(scene==0){ const unsigned char fp[4]={0,0,0,7}; draw_title_sprites(); drawTextLine(FWVER,68,232,fp); }
            else if(scene==1) draw_select_sprites();
            else { drawHUD(); draw_all(); }
        }
    }
    return 0;
}
