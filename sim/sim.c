/* ESP8266 (NodeMCU) system for WebAssembly: Xtensa LX106 CPU interpreter +
   memory bus, GPIO/TIMER/UART peripherals, pin-level VGA (3-bit DAC +
   HSYNC/VSYNC) and PS/2 keyboard device.  Faithful port of sim/xtensa.js and
   sim/esp8266.js (freestanding C, no libc).  Executes real firmware machine
   code; the host (JS) reads the framebuffer and drives the PS/2 device. */
#include <stdint.h>
#include "vgamon.h"
#include "uartmon.h"
#include "sdmon.h"
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int8_t   i8;
typedef int16_t  i16;
typedef int32_t  i32;

/* host imports (JS) */
extern void ps2_edge(int clk, int data);

#define DRAM_BASE  0x3FFE8000u
#define DRAM_SIZE  0x18000u
#define IRAM_BASE  0x40100000u
#define IRAM_SIZE  0x10000u
#define ROM_BASE   0x40000000u
#define ROM_SIZE   0x70000u
#define FLASH_BASE 0x40200000u
#define FLASH_MAX  0x100000u
#define FB_W 320
#define FB_H 240

static u8 dram[DRAM_SIZE];
static u8 iram[IRAM_SIZE];
static u8 flash[FLASH_MAX];
static u8 loadbuf[FLASH_MAX];
static u8 fb[FB_W * FB_H];

/* ---------------- CPU ---------------- */
static i32 A[16];
static u32 PC;
static int SAR;
static u32 cycles;
static int halted;
static u32 trap_pc, trap_word;
static u32 resetPc = IRAM_BASE;

/* ---------------- GPIO / VGA ---------------- */
static u32 gpio_out, gpio_en, gpio_in_ext = 0x5;
static int hsync = 1, vsync = 1, vsyncActive = 0;
static u32 gframes = 0, pixels = 0;
static int beamX = 0, beamY = -1;

/* ---------------- TIMER / UART ---------------- */
static u32 frc1_load, frc1_ctrl, frc1_count, frc1_int;
static u32 frc2_load, frc2_ctrl, frc2_count, frc2_int;
static u32 frc1_acc = 0, frc2_acc = 0;
static int frc1_int_pending = 0;

/* ---------------- CPU interrupt state ---------------- */
/* Xtensa special registers needed for a level-1 (timer) interrupt:
   PS(0xE6) INTENABLE(0xE4) VECBASE(0xE7) INTERRUPT(0xE2) EPC1(0xB1)
   EXCCAUSE(0xE8).  Model: the FRC1 timer raises CPU interrupt line 0
   (INTENABLE bit 0); when enabled and PS.INTLEVEL==0 && !PS.EXCM the CPU
   vectors to VECBASE+0x10, saving PC->EPC1 and PS->EPS1; `rfi 1` returns. */
static u32 ps = 0, intenable = 0, vecbase = 0x40000000u;
static u32 epc1 = 0, eps1 = 0, exccause = 0, excvaddr = 0;

/* ---------------- PS/2 device ---------------- */
static int ps2_clk = 1, ps2_data = 1;
static u8 ps2_queue[512];
static int ps2_qw = 0, ps2_qr = 0;
static u8 ps2_bits[16];
static int ps2_nbits = 0, ps2_bitIdx = -1;
static int ps2_tick = 0, ps2_gap = 0;
static int ps2_bitCycles = 60;

/* ---------------- helpers ---------------- */
#define ADD32(x,y) ((i32)((u32)(x)+(u32)(y)))
#define SUB32(x,y) ((i32)((u32)(x)-(u32)(y)))
#define SHL(x,n)   ((i32)((u32)(x)<<(n)))
#define SHRU(x,n)  ((i32)((u32)(x)>>(n)))
#define SHRS(x,n)  ((i32)((x)>>(n)))

static i32 se(u32 v, int bits) { u32 m = 1u << (bits - 1); return (i32)((v ^ m) - m); }
static const i32 IMM4[16] = { -1, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 16, 32, 64, 128, 256 };

/* forward decls */
static void gpioSet(u32 cur, int wroteOut);
static void gpioReg(u32 off, u32 v);
static void sdSyncBus(void);
static u32 vgaOutOf(u32 out, u32 en);
static int busSelOf(u32 out, u32 en);
static void timerReg(u32 a, u32 v);
static void uartReg(u32 a, u32 v);
static void ioWrite(u32 a, u32 v);
static void ioWrite32(u32 a, u32 v);
static u32  ioRead(u32 a, int sz);
static void wide(u32 w, u32 pc);
static void narrow(u32 w, u32 pc);

/* ---------------- IO ---------------- */
static u32 ioRead(u32 a, int sz) {
  (void)sz;
  if (a >= 0x60000300u && a < 0x60000340u) {
    u32 o = (a - 0x60000300u) >> 2;
    if (o == 0) return gpio_out;
    if (o == 3) return gpio_en;
    if (o == 6) return (gpio_out & gpio_en) | (gpio_in_ext & ~gpio_en);
    return 0;
  }
  if (a >= 0x60000600u && a < 0x60000640u) {
    u32 r = a - 0x60000600u;
    if (r == 0x00) return frc1_load;
    if (r == 0x04) return frc1_count;
    if (r == 0x08) return frc1_ctrl;
    if (r == 0x0C) return frc1_int;
    if (r == 0x20) return frc2_load;
    if (r == 0x24) return frc2_count;
    return 0;
  }
  if (a >= 0x60000000u && a < 0x60000060u) {   /* uart */
    u32 off = a - 0x60000000u;
    if (off == 0x00u) return uartmon_fifo_read();
    if (off == 0x1Cu) return uartmon_status();
    return 0;
  }
  return 0;
}
static void ioWrite(u32 a, u32 v) {
  if (a >= 0x60000300u && a < 0x60000340u) { gpioReg((a - 0x60000300u) >> 2, v); return; }
  if (a >= 0x60000600u && a < 0x60000640u) { timerReg(a, v); return; }
  if (a >= 0x60000000u && a < 0x60000060u) { uartReg(a, v); return; }
}
static void ioWrite32(u32 a, u32 v) {
  if (a >= 0x60000300u && a < 0x60000340u) { gpioReg((a - 0x60000300u) >> 2, v); return; }
  if (a >= 0x60000600u && a < 0x60000640u) { timerReg(a, v); return; }
  if (a >= 0x60000000u && a < 0x60000060u) { uartReg(a, v); return; }
}
static void timerReg(u32 a, u32 v) {
  u32 r = a - 0x60000600u, o = r & 0x1Fu;
  int p1 = (r < 0x20u);
  if (o == 0x00) { if (p1) frc1_load = v; else frc2_load = v; }
  else if (o == 0x04) { if (p1) frc1_count = v; else frc2_count = v; }
  else if (o == 0x08) {
    if (p1) { frc1_ctrl = v; frc1_count = frc1_load; frc1_acc = 0; }
    else { frc2_ctrl = v; frc2_count = frc2_load; frc2_acc = 0; }
  }
  else if (o == 0x0C) {
    if (p1) { frc1_int = v; if (v & 1u) frc1_int_pending = 0; }   /* write 1 clears */
    else frc2_int = v;
  }
}
/* FRC1 clock divider code -> divide factor (ESP8266: 0=/1, 1=/16, 2,3=/256) */
static u32 frc1Div(void) { u32 d = frc1_ctrl & 0xFu; return (d == 1) ? 16u : (d >= 2) ? 256u : 1u; }
static void timerTick(void) {
  if (frc1_ctrl & 0x80u) {                       /* enabled */
    if (++frc1_acc >= frc1Div()) {
      frc1_acc = 0;
      if (frc1_count == 0) {
        frc1_int_pending = 1;
        if (frc1_ctrl & 0x40u) frc1_count = frc1_load;   /* auto-reload */
        else frc1_ctrl &= ~0x80u;                        /* one-shot: stop */
      } else frc1_count--;
    }
  }
  frc2_count++;
}
static void uartReg(u32 a, u32 v) {
  u32 off = a - 0x60000000u;
  if (off == 0x00u) uartmon_fifo_write(v & 0xFFu);
  else if (off == 0x14u) uartmon_set_clkdiv(v);
}

/* ---------------- memory bus ---------------- */
static u8 rd8(u32 a) {
  if (a >= DRAM_BASE && a < DRAM_BASE + DRAM_SIZE) return dram[a - DRAM_BASE];
  if (a >= IRAM_BASE && a < IRAM_BASE + IRAM_SIZE) return iram[a - IRAM_BASE];
  if (a >= FLASH_BASE && a < FLASH_BASE + FLASH_MAX) return flash[a - FLASH_BASE];
  if (a >= ROM_BASE && a < ROM_BASE + ROM_SIZE) return 0;
  if (a >= 0x60000000u) { u32 iv = ioRead(a & ~3u, 32); return (u8)((iv >> ((a & 3) * 8)) & 0xFF); }
  return 0;
}
static u16 rd16(u32 a) {
  if (a >= 0x60000000u) { u32 iv = ioRead(a & ~3u, 32); return (u16)((iv >> ((a & 3) * 8)) & 0xFFFF); }
  return (u16)(rd8(a) | ((u32)rd8(a + 1) << 8));
}
static u32 rd32(u32 a) {
  if (a >= 0x60000000u) return ioRead(a, 32);
  return (u32)rd8(a) | ((u32)rd8(a + 1) << 8) | ((u32)rd8(a + 2) << 16) | ((u32)rd8(a + 3) << 24);
}
static void wr8(u32 a, u32 v) {
  v &= 0xFF;
  if (a >= DRAM_BASE && a < DRAM_BASE + DRAM_SIZE) { dram[a - DRAM_BASE] = (u8)v; return; }
  if (a >= IRAM_BASE && a < IRAM_BASE + IRAM_SIZE) { iram[a - IRAM_BASE] = (u8)v; return; }
  if (a >= FLASH_BASE && a < FLASH_BASE + FLASH_MAX) { flash[a - FLASH_BASE] = (u8)v; return; }
  if (a >= 0x60000000u) ioWrite(a, v);
}
static void wr16(u32 a, u32 v) { wr8(a, v & 0xFF); wr8(a + 1, (v >> 8) & 0xFF); }
static void wr32(u32 a, u32 v) {
  if (a >= 0x60000300u && a < 0x60000340u) {
    u32 off = (a - 0x60000300u) >> 2;
    if (off == 0) { gpioSet(v, 1); return; }
    if (off == 1) { gpioSet(gpio_out | v, 0); return; }
    if (off == 2) { gpioSet(gpio_out & ~v, 0); return; }
    gpioReg(off, v); return;
  }
  if (a >= 0x60000600u && a <= 0x6000062Cu) { ioWrite32(a, v); return; }
  if (a >= 0x60000000u && a < 0x60000060u) { ioWrite32(a, v); return; }
  wr8(a, v & 0xFF); wr8(a + 1, (v >> 8) & 0xFF);
  wr8(a + 2, (v >> 16) & 0xFF); wr8(a + 3, (v >> 24) & 0xFF);
}

/* ---------------- VGA timing analyzer (timing-strict measurement) ----------------
 * Measures the REAL HSYNC/VSYNC edge timing (in CPU cycles) produced by the
 * firmware, so we can check it against a real VGA mode.  Negative sync
 * (idle high, pulse low): falling edge = start of sync pulse. */
static u32 hz_hsync_last, hz_hsync_period, hz_hsync_low_start, hz_hsync_low;
static u32 hz_vsync_last, hz_vsync_period;
static u32 hz_lines_frame, hz_lines_this;
static u32 hz_hsync_sum, hz_hsync_n;         /* averaging within a frame */
static int hz_h_level = 1, hz_v_level = 1;

static void vgaSync(u32 prev, u32 cur) {
  int ph = (int)((prev >> 5) & 1), ch = (int)((cur >> 5) & 1);
  int pv = (int)((prev >> 4) & 1), cv = (int)((cur >> 4) & 1);
  if (ph && !ch) {                                  /* HSYNC falling */
    u32 now = cycles;
    if (hz_hsync_last) { hz_hsync_period = now - hz_hsync_last; hz_hsync_sum += hz_hsync_period; hz_hsync_n++; }
    hz_hsync_last = now; hz_hsync_low_start = now; hz_lines_this++;
  } else if (!ph && ch) {                           /* HSYNC rising */
    hz_hsync_low = cycles - hz_hsync_low_start;
  }
  if (pv && !cv) {                                  /* VSYNC falling */
    u32 now = cycles;
    if (hz_vsync_last) {
      hz_vsync_period = now - hz_vsync_last;
      hz_lines_frame = hz_lines_this;
      if (hz_hsync_n) { hz_hsync_period = hz_hsync_sum / hz_hsync_n; }
    }
    hz_vsync_last = now; hz_lines_this = 0; hz_hsync_sum = 0; hz_hsync_n = 0;
  }
  hz_h_level = ch; hz_v_level = cv;
}

/* ---------------- GPIO + VGA beam ---------------- */
static int busSelOf(u32 out, u32 en) {
  return ((out & en & (1u << 16)) != 0);
}
static u32 vgaOutOf(u32 out, u32 en) {
  u32 rgb = (out & en) & 0xE000u;
  if (busSelOf(out, en)) rgb = 0;
  return (out & ~0xE000u) | rgb;
}
static void sdSyncBus(void) {
  int s = busSelOf(gpio_out, gpio_en);
  u32 host = gpio_out & gpio_en;
  int cs = s ? (int)((host >> 15) & 1u) : 1;
  int sck = s ? (int)((host >> 14) & 1u) : 0;
  int mosi = s ? (int)((host >> 13) & 1u) : 1;
  int cont = s && ((gpio_en & (1u << 12)) != 0);
  sdmon_set_pins(s, cs, sck, mosi, cont);
  int miso = s ? sdmon_do_line() : 0;
  gpio_in_ext = (gpio_in_ext & ~(1u << 12)) | ((u32)miso << 12);
}
static void gpioSet(u32 cur, int wroteOut) {
  u32 prev = gpio_out; gpio_out = cur;
  vgaSync(prev, cur);
  if ((prev & 0x20u) && !(cur & 0x20u)) { beamX = 0; beamY++; }
  if ((prev & 0x10u) && !(cur & 0x10u)) { beamX = 0; beamY = -1; vsyncActive = 1; gframes++; }
  hsync = (int)((cur >> 5) & 1); vsync = (int)((cur >> 4) & 1);
  if (wroteOut) {
    u32 vo = vgaOutOf(cur, gpio_en);
    int idx = (int)(((vo >> 13) & 1) | (((vo >> 14) & 1) << 1) | (((vo >> 15) & 1) << 2));
    if (beamY >= 0 && beamY < FB_H && beamX < FB_W) fb[beamY * FB_W + beamX] = (u8)idx;
    beamX++; pixels++;
  }
  sdSyncBus();
}
static void gpioReg(u32 off, u32 v) {
  u32 prev = gpio_out; int wroteOut = 0;
  switch (off) {
    case 0x00: gpio_out = v; wroteOut = 1; break;
    case 0x01: gpio_out |= v; break;
    case 0x02: gpio_out &= ~v; break;
    case 0x03: gpio_en = v; break;
    case 0x04: gpio_en |= v; break;
    case 0x05: gpio_en &= ~v; break;
    default: break;
  }
  vgaSync(prev, gpio_out);
  u32 cur = gpio_out;
  if ((prev & (1u << 5)) && !(cur & (1u << 5))) { beamX = 0; beamY++; }             /* hsync 1->0 */
  if ((prev & (1u << 4)) && !(cur & (1u << 4))) { beamX = 0; beamY = -1; vsyncActive = 1; gframes++; }
  hsync = (int)((cur >> 5) & 1); vsync = (int)((cur >> 4) & 1);
  if (wroteOut) {
    u32 vo = vgaOutOf(cur, gpio_en);
    int idx = (int)(((vo >> 13) & 1) | (((vo >> 14) & 1) << 1) | (((vo >> 15) & 1) << 2));
    if (beamY >= 0 && beamY < FB_H && beamX < FB_W) fb[beamY * FB_W + beamX] = (u8)idx;
    beamX++; pixels++;
  }
  sdSyncBus();
}

/* ---------------- PS/2 device ---------------- */
static void ps2SetInput(void) {
  u32 v = ((ps2_clk ? 1u : 0u) | (ps2_data ? 4u : 0u)) & 0x5u;
  u32 old = gpio_in_ext & 0x5u;
  gpio_in_ext = (gpio_in_ext & ~0x5u) | v;
  if (v != old) ps2_edge(ps2_clk, ps2_data);
}
static void ps2Send(u8 sc) { ps2_queue[ps2_qw & 511] = sc; ps2_qw++; }
static void ps2MakeFrame(u8 sc) {
  int parity = 1; ps2_nbits = 0;
  ps2_bits[ps2_nbits++] = 0;
  for (int i = 0; i < 8; i++) { int b = (sc >> i) & 1; ps2_bits[ps2_nbits++] = (u8)b; parity ^= b; }
  ps2_bits[ps2_nbits++] = (u8)parity;
  ps2_bits[ps2_nbits++] = 1;
}
static void ps2Tick(void) {
  ps2_tick++;
  if (ps2_bitIdx < 0) {
    ps2_clk = 1; ps2_data = 1; ps2SetInput();
    if (ps2_qw != ps2_qr) {
      if (ps2_gap > 0) { ps2_gap--; return; }
      u8 sc = ps2_queue[ps2_qr & 511]; ps2_qr++;
      ps2MakeFrame(sc); ps2_bitIdx = 0; ps2_tick = 0;
    }
    return;
  }
  int phase = ps2_tick % ps2_bitCycles;
  int cur = ps2_bits[ps2_bitIdx];
  ps2_data = cur;
  ps2_clk = (phase < ps2_bitCycles / 2) ? 0 : 1;
  if (ps2_tick % ps2_bitCycles == ps2_bitCycles - 1) {
    ps2_bitIdx++;
    if (ps2_bitIdx >= ps2_nbits) { ps2_bitIdx = -1; ps2_clk = 1; ps2_data = 1; ps2_gap = ps2_bitCycles; }
  }
  ps2SetInput();
}

/* ---------------- CPU ---------------- */
static void trap(u32 w, u32 pc) { halted = 1; trap_pc = pc; trap_word = w; }

static void step(void) {
  u32 pc = PC, b0, w; int len;
  /* level-1 interrupt check (Xtensa takes interrupts between instructions) */
  if (!halted && frc1_int_pending && (intenable & 1u) &&
      ((ps & 0xFu) == 0) && !(ps & 0x10u)) {
    eps1 = ps; epc1 = PC;
    ps = (ps & ~0xFu) | 1u; ps |= 0x10u;      /* INTLEVEL=1, EXCM=1 */
    PC = vecbase + 0x10u;                      /* level-1 vector */
    return;
  }
  if (pc >= IRAM_BASE && pc < IRAM_BASE + IRAM_SIZE) {
    u32 o = pc - IRAM_BASE; b0 = iram[o];
    if ((b0 & 0xF) >= 8) { w = b0 | ((u32)iram[o + 1] << 8); len = 2; }
    else { w = b0 | ((u32)iram[o + 1] << 8) | ((u32)iram[o + 2] << 16); len = 3; }
  } else if (pc >= FLASH_BASE && pc < FLASH_BASE + FLASH_MAX) {
    u32 o = pc - FLASH_BASE; b0 = flash[o];
    if ((b0 & 0xF) >= 8) { w = b0 | ((u32)flash[o + 1] << 8); len = 2; }
    else { w = b0 | ((u32)flash[o + 1] << 8) | ((u32)flash[o + 2] << 16); len = 3; }
  } else {
    b0 = rd8(pc);
    if ((b0 & 0xF) >= 8) { w = b0 | ((u32)rd8(pc + 1) << 8); len = 2; }
    else { w = b0 | ((u32)rd8(pc + 1) << 8) | ((u32)rd8(pc + 2) << 16); len = 3; }
  }
  PC = pc + (u32)len;
  cycles++;
  if ((w & 0xF) >= 8) narrow(w, pc);
  else wide(w, pc);
}

static void wide(u32 w, u32 pc) {
  u32 op0 = w & 0xF, t = (w >> 4) & 0xF, s = (w >> 8) & 0xF, r = (w >> 12) & 0xF,
      op1 = (w >> 16) & 0xF, op2 = (w >> 20) & 0xF;
  switch (op0) {
  case 0x0:
    if (op1 == 0 && op2 == 0) {
      if (r == 0 && t == 0xC) { A[0] = (i32)(pc + 3); PC = (u32)A[s]; return; }   /* CALLX0 */
      if (r == 0 && t == 0x8) { PC = (u32)A[s]; return; }                          /* RET */
      if (r == 0 && t == 0xa) { PC = (u32)A[s]; return; }                          /* JX */
      if (r == 3 && t == 0x1) { PC = epc1; ps = eps1; return; }                    /* RFI (level s) */
      if (r == 2 && (t == 0xC || t == 0x0 || t == 0x1)) return;                    /* MEMW/ISYNC/RSYNC */
      if (r == 0 && t == 0x0) { A[0] = (i32)(pc + 3); PC = (u32)A[s]; return; }    /* CALLX0 alias */
      trap(w, pc); return;
    }
    if (op1 == 0 && op2 == 6) {                                                    /* ABS / NEG */
      A[r] = (s == 1) ? (A[t] < 0 ? SUB32(0, A[t]) : A[t]) : SUB32(0, A[t]);
      return;
    }
    if (op1 == 1) {                                                                /* shifts + 16-bit mul */
      switch (op2) {
        case 0: case 1: { u32 sh = (32 - (((op2 << 4) | t) & 0x1F)) & 0x1F; A[r] = SHL(A[s], sh); return; }
        case 2: case 3: { u32 sh = ((op2 & 1) << 4) | s; A[r] = SHRS(A[t], sh); return; }
        case 4: case 5: { u32 sh = ((op2 & 1) << 4) | s; A[r] = SHRU(A[t], sh); return; }
        case 8: { u32 s8 = (u32)SAR; if (s8 == 0) A[r] = A[t]; else A[r] = (i32)(((u32)A[t] >> s8) | ((u32)A[s] << (32 - s8))); return; }
        case 9: A[r] = (SAR >= 32) ? 0 : SHRU(A[t], (u32)SAR); return;
        case 0xA: A[r] = (SAR >= 32) ? 0 : SHL(A[s], (u32)SAR); return;
        case 0xB: A[r] = (SAR >= 32) ? (A[t] < 0 ? -1 : 0) : SHRS(A[t], (u32)SAR); return;
        case 0xC: A[r] = (i32)((u32)(u16)A[s] * (u32)(u16)A[t]); return;            /* MUL16U */
        case 0xD: A[r] = (i32)((i32)(i16)A[s] * (i32)(i16)A[t]); return;            /* MUL16S */
      }
      trap(w, pc); return;
    }
    switch (op1) {
      case 0:
        switch (op2) {
          case 1: A[r] = A[s] & A[t]; return;
          case 2: A[r] = A[s] | A[t]; return;
          case 3: A[r] = A[s] ^ A[t]; return;
          case 8: A[r] = ADD32(A[s], A[t]); return;
          case 9: A[r] = ADD32(SHL(A[s], 1), A[t]); return;   /* ADDX2 */
          case 0xA: A[r] = ADD32(SHL(A[s], 2), A[t]); return; /* ADDX4 */
          case 0xB: A[r] = ADD32(SHL(A[s], 3), A[t]); return; /* ADDX8 */
          case 0xC: A[r] = SUB32(A[s], A[t]); return;
          case 0xD: A[r] = SUB32(SHL(A[s], 1), A[t]); return; /* SUBX2 */
          case 0xE: A[r] = SUB32(SHL(A[s], 2), A[t]); return; /* SUBX4 */
          case 0xF: A[r] = SUB32(SHL(A[s], 3), A[t]); return; /* SUBX8 */
          case 4:
            if (r == 0 || r == 1) SAR = (int)(A[s] & 0x1F);
            else if (r == 2) SAR = (int)((A[s] & 3) << 3);
            else SAR = (int)((4 - (A[s] & 3)) << 3);
            return;
        }
        break;
      case 2:
        switch (op2) {                                          /* matches js Math.imul (low 32) */
          case 8: A[r] = (i32)((u32)A[s] * (u32)A[t]); return;
          case 0xA: A[r] = (i32)((u32)A[s] * (u32)A[t]); return;
          case 0xB: A[r] = (i32)((u32)A[s] * (u32)A[t]); return;
        }
        break;
      case 3:
        if (op2 == 0) {                                  /* RSR: sr=(r<<4)|s */
          u32 sr = (r << 4) | s; u32 v;
          if (sr == 234) v = cycles;                     /* CCOUNT */
          else if (sr == 3) v = (u32)SAR;                /* SAR */
          else if (sr == 230) v = ps;                    /* PS */
          else if (sr == 231) v = vecbase;               /* VECBASE */
          else if (sr == 228) v = intenable;             /* INTENABLE */
          else if (sr == 226) v = (u32)(frc1_int_pending ? 1u : 0u); /* INTERRUPT */
          else if (sr == 177) v = epc1;                  /* EPC1 */
          else if (sr == 232) v = exccause;              /* EXCCAUSE */
          else v = 0;
          A[t] = (i32)v; return;
        }
        if (op2 == 1) {                                  /* WSR */
          u32 sr = (r << 4) | s;
          if (sr == 3) SAR = (int)(A[t] & 0x1F);
          else if (sr == 234) cycles = (u32)A[t];
          else if (sr == 230) ps = (u32)A[t];            /* PS */
          else if (sr == 231) vecbase = (u32)A[t];       /* VECBASE */
          else if (sr == 228) intenable = (u32)A[t];     /* INTENABLE */
          else if (sr == 177) epc1 = (u32)A[t];          /* EPC1 (rare) */
          return;
        }
        switch (op2) {
          case 4: A[r] = A[s] < A[t] ? A[s] : A[t]; return;
          case 5: A[r] = A[s] > A[t] ? A[s] : A[t]; return;
          case 8: if (A[t] == 0) A[r] = A[s]; return;
          case 9: if (A[t] != 0) A[r] = A[s]; return;
          case 0xA: if (A[t] < 0) A[r] = A[s]; return;
          case 0xB: if (A[t] >= 0) A[r] = A[s]; return;
        }
        break;
      case 4: case 5: {
        u32 sh = s | ((op1 & 1) << 4);
        u32 width = op2 + 1;
        u32 mask = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
        A[r] = (i32)(((u32)A[t] >> sh) & mask); return;
      }
    }
    trap(w, pc); return;

  case 0x1: {                                                   /* L32R */
    u32 off = (w >> 8) & 0xFFFF;
    u32 base = (pc + 3) & ~3u;
    u32 target = base + ((u32)se(off, 16) << 2);
    A[t] = (i32)rd32(target); return;
  }

  case 0x2: {                                                   /* RRI8 */
    u32 sub = (w >> 12) & 0xF, imm = (w >> 16) & 0xFF; i32 ims = se(imm, 8);
    switch (sub) {
      case 0x0: A[t] = rd8((u32)(A[s] + (i32)imm)); return;
      case 0x1: A[t] = rd16((u32)(A[s] + ((i32)imm << 1))); return;
      case 0x9: A[t] = se(rd16((u32)(A[s] + ((i32)imm << 1))), 16); return;
      case 0x2: A[t] = (i32)rd32((u32)(A[s] + ((i32)imm << 2))); return;
      case 0x4: wr8((u32)(A[s] + (i32)imm), (u32)A[t]); return;
      case 0x5: wr16((u32)(A[s] + ((i32)imm << 1)), (u32)A[t]); return;
      case 0x6: wr32((u32)(A[s] + ((i32)imm << 2)), (u32)A[t]); return;
      case 0xA: { u32 imm12 = (((w >> 8) & 0xF) << 8) | imm; A[t] = se(imm12, 12); return; } /* MOVI */
      case 0xC: A[t] = ADD32(A[s], ims); return;                 /* ADDI */
      case 0xD: A[t] = ADD32(A[s], ims << 8); return;            /* ADDMI */
    }
    trap(w, pc); return;
  }

  case 0x5: {                                                   /* CALL0 */
    i32 o = se((w >> 6) & 0x3FFFF, 18);
    u32 b = (pc + 4) & ~3u;
    A[0] = (i32)(pc + 3);
    PC = b + ((u32)o << 2); return;
  }

  case 0x6: {                                                   /* J / compare / immediate branches */
    if ((t & 3) == 0) {
      i32 jo = se((w >> 6) & 0x3FFFF, 18);
      PC = (u32)((i32)(pc + 4) + jo); return;
    }
    u32 cc = t, fam = cc & 3;
    if (fam == 1) {
      i32 roff = se((w >> 12) & 0xFFF, 12);
      u32 rtarget = (u32)((i32)(pc + 4) + roff);
      i32 reg = A[s];
      int take = (cc == 1) ? (reg == 0) : (cc == 5) ? (reg != 0) : (cc == 9) ? (reg < 0) : (reg >= 0);
      if (take) PC = rtarget; return;
    } else {
      i32 imm4 = IMM4[(w >> 12) & 0xF], off8 = se((w >> 16) & 0xFF, 8);
      u32 itarget = (u32)((i32)(pc + 4) + off8);
      i32 sv = A[s]; u32 uv = (u32)A[s]; int take2;
      if (fam == 2) {
        switch (cc) { case 2: take2 = (sv == imm4); break;
                      case 6: take2 = (sv != imm4); break;
                      case 0xA: take2 = (sv < imm4); break;
                      default: take2 = (sv >= imm4); }
      } else {
        switch (cc) { case 0xB: take2 = (uv < (u32)imm4); break;
                      default: take2 = (uv >= (u32)imm4); }
      }
      if (take2) PC = itarget; return;
    }
  }

  case 0x7: {                                                   /* register / bit branches */
    u32 cond = r;
    i32 off = se((w >> 16) & 0xFF, 8);
    u32 tgt = (u32)((i32)(pc + 4) + off);
    switch (cond) {
      case 1: if (A[s] == A[t]) PC = tgt; return;               /* BEQ */
      case 9: if (A[s] != A[t]) PC = tgt; return;               /* BNE */
      case 2: if (A[s] < A[t]) PC = tgt; return;                /* BLT */
      case 0xA: if (A[s] >= A[t]) PC = tgt; return;             /* BGE */
      case 3: if ((u32)A[s] < (u32)A[t]) PC = tgt; return;      /* BLTU */
      case 0xB: if ((u32)A[s] >= (u32)A[t]) PC = tgt; return;   /* BGEU */
      case 6: if ((((u32)A[s] >> t) & 1) == 0) PC = tgt; return;   /* BBCI */
      case 0xE: if ((((u32)A[s] >> t) & 1) == 1) PC = tgt; return; /* BBSI */
      case 0: if ((A[s] & A[t]) == 0) PC = tgt; return;         /* BNONE */
      case 8: if ((A[s] & A[t]) != 0) PC = tgt; return;         /* BANY */
      case 4: if ((A[s] & A[t]) == A[t]) PC = tgt; return;      /* BALL */
      case 0xC: if ((A[s] & A[t]) != A[t]) PC = tgt; return;    /* BNALL */
      case 5: if ((((u32)A[s] >> ((u32)A[t] & 31)) & 1) == 0) PC = tgt; return; /* BBC */
      case 0xD: if ((((u32)A[s] >> ((u32)A[t] & 31)) & 1) == 1) PC = tgt; return; /* BBS */
    }
    trap(w, pc); return;
  }
  }
  trap(w, pc);
}

static void narrow(u32 w, u32 pc) {
  u32 op0 = w & 0xF, t = (w >> 4) & 0xF, s = (w >> 8) & 0xF, r = (w >> 12) & 0xF;
  switch (op0) {
    case 0x8: A[t] = (i32)rd32((u32)(A[s] + (i32)(((w >> 12) & 0xF) << 2))); return; /* L32I.N */
    case 0x9: wr32((u32)(A[s] + (i32)(((w >> 12) & 0xF) << 2)), (u32)A[t]); return;  /* S32I.N */
    case 0xA: A[r] = ADD32(A[s], A[t]); return;                                      /* ADD.N */
    case 0xB: { i32 ni = (t == 0) ? -1 : (i32)t; A[r] = ADD32(A[s], ni); return; }   /* ADDI.N */
    case 0xC:
      if (t & 8) {
        u32 off6 = ((t & 3) << 4) | r;
        u32 tgt = (u32)((i32)(pc + 4) + (i32)off6);
        int take = (t & 4) ? (A[s] != 0) : (A[s] == 0);
        if (take) PC = tgt; return;
      }
      { u32 imm7 = (((w >> 4) & 0xF) << 4) | ((w >> 12) & 0xF); A[s] = (i32)((imm7 >= 96) ? (imm7 - 128) : imm7); return; } /* MOVI.N */
    case 0xD:
      if (w == 0xF00D) { PC = (u32)A[0]; return; }   /* RET.N */
      if (w == 0xF03D) return;                        /* NOP.N */
      A[t] = A[s]; return;                            /* MOV.N */
  }
  trap(w, pc);
}

static void cpuReset(void) {
  for (int i = 0; i < 16; i++) A[i] = 0;
  PC = resetPc; SAR = 0; cycles = 0; halted = 0; trap_pc = 0; trap_word = 0;
}

/* ---------------- host API ---------------- */
void sim_reset(void);

void sim_init(void) {
  resetPc = IRAM_BASE;
  sdmon_init();
  sim_reset();
}

void sim_reset(void) {
  for (u32 i = 0; i < DRAM_SIZE; i++) dram[i] = 0;
  for (u32 i = 0; i < IRAM_SIZE; i++) iram[i] = 0;
  for (u32 i = 0; i < (u32)(FB_W * FB_H); i++) fb[i] = 0;
  gpio_out = 0; gpio_en = 0; gpio_in_ext = 0x5;
  beamX = 0; beamY = -1; vsyncActive = 0; gframes = 0;
  ps2_clk = 1; ps2_data = 1;
  ps2_qw = ps2_qr = 0; ps2_nbits = 0; ps2_bitIdx = -1; ps2_tick = 0; ps2_gap = 0;
  frc1_load = frc1_ctrl = frc1_count = frc1_int = 0;
  frc2_load = frc2_ctrl = frc2_count = frc2_int = 0;
  frc1_acc = frc2_acc = 0; frc1_int_pending = 0;
  ps = 0; intenable = 0; vecbase = 0x40000000u;
  epc1 = eps1 = exccause = excvaddr = 0;
  vgamon_reset();
  uartmon_reset();
  sdmon_power_cycle();
  sdSyncBus();
  cpuReset();
}

void sim_load(int n) {
  u8 *bytes = loadbuf;
  if (n > 0 && bytes[0] == 0xE9) {
    int nseg = bytes[1]; u32 off = 4;
    u32 segaddr[256], seglen[256];
    for (int i = 0; i < nseg; i++) {
      segaddr[i] = (u32)bytes[off] | ((u32)bytes[off + 1] << 8) | ((u32)bytes[off + 2] << 16) | ((u32)bytes[off + 3] << 24);
      seglen[i]  = (u32)bytes[off + 4] | ((u32)bytes[off + 5] << 8) | ((u32)bytes[off + 6] << 16) | ((u32)bytes[off + 7] << 24);
      off += 8;
    }
    for (int i = 0; i < nseg; i++) {
      u32 a = segaddr[i], l = seglen[i];
      for (u32 k = 0; k < l; k++) wr8(a + k, bytes[off + k]);
      off += l;
    }
    resetPc = IRAM_BASE;
    return;
  }
  for (int j = 0; j < n; j++) iram[j] = bytes[j];
  resetPc = IRAM_BASE;
}

static int mon_on = 0;
void sim_mon_set(int on) { mon_on = on; vgamon_set_enabled(on); }
void sim_set_cpu_hz(int hz) { vgamon_set_cpu_hz((u32)hz); uartmon_set_cpu_hz((u32)hz); }
void sim_uart_set(int on) { uartmon_set_enabled(on); }

u32 sim_run(int maxCycles) {
  u32 end = cycles + (u32)maxCycles;
  while (!halted && cycles < end) {
    step();
    if (ps2_bitIdx >= 0 || ps2_qw != ps2_qr || ps2_gap > 0) ps2Tick();
    else ps2_tick++;
    uartmon_advance();
    if (mon_on) vgamon_advance(vgaOutOf(gpio_out, gpio_en));
    timerTick();
  }
  return cycles;
}

void sim_ps2_send(int sc) { ps2Send((u8)sc); }
void sim_ps2_send_break(int sc) { ps2Send(0xF0); ps2Send((u8)sc); }
void sim_set_ps2_bitcycles(int n) { ps2_bitCycles = n; }

u8 *sim_loadbuf(void) { return loadbuf; }
u8 *sim_fb(void) { return fb; }
int sim_frames(void) { return (int)gframes; }
u32 sim_gpio_out(void) { return gpio_out; }
int sim_ps2_clk(void) { return ps2_clk; }
int sim_ps2_data(void) { return ps2_data; }
u32 sim_pc(void) { return PC; }
u32 sim_cycles(void) { return cycles; }
int sim_halted(void) { return halted; }
int sim_beamx(void) { return beamX; }
int sim_beamy(void) { return beamY; }
u32 sim_pixels(void) { return pixels; }
u32 sim_trap_word(void) { return trap_word; }
u32 sim_trap_pc(void) { return trap_pc; }
u32 sim_peek32(u32 a) { return rd32(a); }   /* debug/verification: read by CPU address */
int sim_peek8(u32 a) { return (int)rd8(a); }

/* VGA timing analyzer: report the firmware's REAL sync timing (in CPU cycles) */
u32 sim_hsync_period(void) { return hz_hsync_period; }
u32 sim_vsync_period(void) { return hz_vsync_period; }
u32 sim_hsync_low(void) { return hz_hsync_low; }
u32 sim_lines_per_frame(void) { return hz_lines_frame; }
int sim_hsync_level(void) { return hz_h_level; }
int sim_vsync_level(void) { return hz_v_level; }

/* strict VGA monitor (independent model) */
u8 *sim_mon_fb(void) { return vgamon_fb(); }
int sim_mon_locked(void) { return vgamon_locked(); }
u32 sim_mon_hfreq(void) { return vgamon_hfreq(); }
u32 sim_mon_vfreq(void) { return vgamon_vfreq(); }
u32 sim_mon_vlines(void) { return vgamon_vlines(); }
u32 sim_mon_hticks(void) { return vgamon_hticks(); }
int sim_mon_w(void) { return vgamon_width(); }
int sim_mon_h(void) { return vgamon_height(); }

/* strict UART + terminal bridge */
u32 sim_uart_baud(void) { return uartmon_baud(); }
int sim_uart_take(void) { return uartmon_take_tx(); }
void sim_uart_send(int c) { uartmon_send_rx(c); }
int sim_uart_tx_line(void) { return uartmon_tx_line(); }
int sim_uart_rx_line(void) { return uartmon_rx_line(); }
u32 sim_uart_tx_count(void) { return uartmon_tx_count(); }
u32 sim_uart_rx_count(void) { return uartmon_rx_count(); }
int sim_uart_enabled(void) { return uartmon_enabled(); }

/* SD card model interface (4 MiB image + status/logs) */
static u32 sd_status_words[35];
u32 *sim_sd_status(void) { sdmon_info(sd_status_words); return sd_status_words; }
u8 *sim_sd_mem(void) { return sdmon_mem(); }
u32 sim_sd_size(void) { return sdmon_size(); }
u32 *sim_sd_logs(int limit) { return sdmon_logs(limit); }
int sim_sd_log_count(void) { return sdmon_log_count(); }
void sim_sd_set_present(int on) { sdmon_set_present(on); sdSyncBus(); }
void sim_sd_format(void) { sdmon_format(); sdSyncBus(); }
void sim_sd_power_cycle(void) { sdmon_power_cycle(); sdSyncBus(); }
void sim_sd_load_done(void) { sdmon_load_done(); sdSyncBus(); }
u32 sim_gpio_en(void) { return gpio_en; }
u32 sim_gpio_in(void) { return (gpio_out & gpio_en) | (gpio_in_ext & ~gpio_en); }
