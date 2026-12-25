/* Strict VGA monitor model — see vgamon.h.
 *
 * Models a "most basic" VGA monitor, fixed 640x480@60:
 *   pixel clock 25.175 MHz, 800 px/line (640 active), 525 lines (480 active),
 *   negative HSYNC/VSYNC.  The monitor has its OWN time base (pixel clock) and
 *   samples the pin signal asynchronously relative to the CPU (~80 MHz) — so a
 *   firmware whose pixel rate/sync differs is sampled realistically.
 *   It "locks" only if the incoming H/V sync frequencies are in range. */
#include "vgamon.h"

#define PIXEL_HZ  25175000u              /* 640x480@60 pixel clock */

/* CPU clock the firmware is running at (default = ESP8266 boot clock; set to
 * 160000000 for an overclocked part).  The monitor keeps its own 25.175 MHz
 * pixel clock, so this is what makes the model honour the real CPU rate. */
static uint32_t cpu_hz = 80000000u;
void vgamon_set_cpu_hz(uint32_t hz) { if (hz) cpu_hz = hz; }
uint32_t vgamon_cpu_hz(void) { return cpu_hz; }

#define H_ACTIVE  640
#define H_FP      16
#define H_SYNC    96
#define H_BP      48
#define H_TOTAL   (H_ACTIVE + H_FP + H_SYNC + H_BP)   /* 800 */
#define V_ACTIVE  480
#define V_FP      10
#define V_SYNC    2
#define V_BP      33
#define V_TOTAL   (V_ACTIVE + V_FP + V_SYNC + V_BP)   /* 525 */

#define H_START   (H_SYNC + H_BP)        /* 144: first active pixel */
#define V_START   (V_SYNC + V_BP)        /* 35 : first active line  */

/* accepted sync ranges of this basic 640x480@60 monitor */
#define H_MIN 29000u
#define H_MAX 34000u
#define V_MIN 55u
#define V_MAX 65u

#define W 640
#define H 480

static uint8_t  fb[W * H];
static int      enabled;
static uint32_t acc;                     /* fractional pixel-clock accumulator */
static uint32_t tickcount;
static int      hcount, vcount;
static int      hs_prev = 1, vs_prev = 1;
static uint32_t last_hedge, hticks;
static uint32_t lines_this, vlines;
static uint32_t hfreq, vfreq;
static int      locked;

void vgamon_reset(void) {
    for (int i = 0; i < W * H; i++) fb[i] = 0;
    acc = 0; tickcount = 0; hcount = 0; vcount = 0;
    hs_prev = 1; vs_prev = 1; last_hedge = 0; hticks = 0;
    lines_this = 0; vlines = 0; hfreq = 0; vfreq = 0; locked = 0;
}
void vgamon_set_enabled(int on) { enabled = on; if (on) vgamon_reset(); }

static void tick(uint32_t gpio) {
    uint32_t rgb = ((gpio >> 13) & 1) | (((gpio >> 14) & 1) << 1) | (((gpio >> 15) & 1) << 2);
    int hs = (int)((gpio >> 5) & 1), vs = (int)((gpio >> 4) & 1);

    if (hs_prev == 1 && hs == 0) {                     /* HSYNC active (falling) */
        hticks = tickcount - last_hedge;
        last_hedge = tickcount;
        hcount = 0;
        vcount++;
        lines_this++;
        if (hticks) hfreq = PIXEL_HZ / hticks;
    }
    if (vs_prev == 1 && vs == 0) {                     /* VSYNC active (falling) */
        if (hticks && lines_this) {
            vlines = lines_this;
            vfreq = PIXEL_HZ / (hticks * vlines);
        }
        lines_this = 0;
        vcount = 0;
        locked = (hfreq >= H_MIN && hfreq <= H_MAX && vfreq >= V_MIN && vfreq <= V_MAX);
    }
    hs_prev = hs; vs_prev = vs;

    if (hcount >= H_START && hcount < H_START + H_ACTIVE &&
        vcount >= V_START && vcount < V_START + V_ACTIVE)
        fb[(vcount - V_START) * W + (hcount - H_START)] = (uint8_t)rgb;

    hcount++;
    if (hcount >= H_TOTAL * 2) hcount = 0;             /* free-run safety */
    tickcount++;
}

void vgamon_advance(uint32_t gpio) {
    if (!enabled) return;
    acc += PIXEL_HZ;
    if (acc >= cpu_hz) { acc -= cpu_hz; tick(gpio); }
}

uint8_t *vgamon_fb(void)     { return fb; }
int      vgamon_locked(void) { return locked; }
uint32_t vgamon_hfreq(void)  { return hfreq; }
uint32_t vgamon_vfreq(void)  { return vfreq; }
uint32_t vgamon_vlines(void) { return vlines; }
uint32_t vgamon_hticks(void) { return hticks; }
int      vgamon_width(void)  { return W; }
int      vgamon_height(void) { return H; }
