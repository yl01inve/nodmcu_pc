/* NodeMCU PC — BIOS firmware (bare-metal, no SDK, real ESP8266 machine code).
 *
 * Only touches the GPIO peripheral as the hardware design specifies.  Output is
 * now via the shared vga module (framebuffer + espvgax2 timing = valid VGA).
 * The 40x15 text grid is rendered into the framebuffer; the refresh runs inside
 * the per-scanline blanking hook, and PS/2 is polled there too. */
#include "vga.h"

#define GPIO_IN (*(volatile unsigned *)0x60000318)
#define PIN_R 13

#define SCRW 40
#define SCRH 15

extern const unsigned char font[95 * 16];

static void run_cmd(const char *);
static void prompt(void);

static unsigned char screen[SCRH][SCRW];
static unsigned char col[SCRH][SCRW];
static int crow, ccol;
static char inbuf[SCRW];
static int inlen;

/* ---- framebuffer text rendering ---- */
static int cur_on = 1;
static int dirty = 1, rr = 0, rc = 0;

static void blit_cell(int r, int c) {
    int ch = screen[r][c];
    if (ch < 32 || ch > 126) ch = 32;
    unsigned color = (unsigned)col[r][c];
    const unsigned char *g = &font[(ch - 32) * 16];
    unsigned char *d = &vga_fb[r * 16][c * 8];
    for (int gy = 0; gy < 16; gy++) {
        unsigned bits = g[gy];
        int cu = (r == crow && c == ccol && cur_on && gy >= 13);
        unsigned char *row = d + gy * VGA_MAXW;
        for (int gx = 0; gx < 8; gx++) {
            unsigned px = ((bits >> (7 - gx)) & 1) ? color : 0;
            if (cu) px = 7;
            row[gx] = (unsigned char)px;
        }
    }
}
static void mark_dirty(void) { dirty = 1; rr = 0; rc = 0; }
static void render_step(void) {                 /* one cell per scanline in the slack */
    if (!dirty) return;
    blit_cell(rr, rc);
    if (++rc >= SCRW) { rc = 0; if (++rr >= SCRH) { rr = 0; dirty = 0; } }
}

/* ---------------- text grid ---------------- */
static void scroll(void) {
    for (int r = 0; r < SCRH - 1; r++)
        for (int c = 0; c < SCRW; c++) { screen[r][c] = screen[r + 1][c]; col[r][c] = col[r + 1][c]; }
    for (int c = 0; c < SCRW; c++) { screen[SCRH - 1][c] = ' '; col[SCRH - 1][c] = 7; }
    mark_dirty();
}
static void newline(void) { ccol = 0; if (++crow >= SCRH) { scroll(); crow = SCRH - 1; } }
static void putch(int ch, int color) {
    if (ch == '\n') { newline(); return; }
    if (ch == '\r') { ccol = 0; return; }
    if (ch == '\b') { if (ccol > 0) { ccol--; screen[crow][ccol] = ' '; blit_cell(crow, ccol); } return; }
    screen[crow][ccol] = (unsigned char)ch; col[crow][ccol] = (unsigned char)color;
    blit_cell(crow, ccol);
    if (++ccol >= SCRW) newline();
}
static void puts_c(const char *s, int color) { while (*s) putch(*s++, color); }

/* ---------------- tiny string helpers ---------------- */
static int streq_ci(const char *a, const char *b) {
    int i = 0;
    for (;;) { int ca = a[i], cb = b[i];
        if (ca >= 'a' && ca <= 'z') ca -= 32;
        if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return 0;
        if (ca == 0) return 1; i++; }
}
static int starts_ci(const char *a, const char *b) {
    int i = 0;
    for (;;) { int cb = b[i]; if (cb == 0) return 1;
        int ca = a[i]; if (ca >= 'a' && ca <= 'z') ca -= 32; if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return 0; i++; }
}
static int is_space(int c) { return c == ' ' || c == '\t'; }

/* ---------------- PS/2 Set-2 scan code -> ASCII ---------------- */
static const char kbase[256] = {
    [0x16] = '1',[0x1E] = '2',[0x26] = '3',[0x25] = '4',[0x2E] = '5',[0x36] = '6',[0x3D] = '7',
    [0x3E] = '8',[0x46] = '9',[0x45] = '0',[0x4E] = '-',[0x55] = '=',[0x0E] = '`',
    [0x15] = 'q',[0x1D] = 'w',[0x24] = 'e',[0x2D] = 'r',[0x2C] = 't',[0x35] = 'y',[0x3C] = 'u',
    [0x43] = 'i',[0x44] = 'o',[0x4D] = 'p',[0x54] = '[',[0x5B] = ']',[0x5D] = '\\',
    [0x1C] = 'a',[0x1B] = 's',[0x23] = 'd',[0x2B] = 'f',[0x34] = 'g',[0x33] = 'h',[0x3B] = 'j',
    [0x42] = 'k',[0x4B] = 'l',[0x4C] = ';',[0x52] = '\'',
    [0x1A] = 'z',[0x22] = 'x',[0x21] = 'c',[0x2A] = 'v',[0x32] = 'b',[0x31] = 'n',[0x3A] = 'm',
    [0x41] = ',',[0x49] = '.',[0x4A] = '/',[0x29] = ' ', [0x5A] = '\n',[0x66] = '\b'
};
static const char kshift[256] = {
    [0x16] = '!',[0x1E] = '@',[0x26] = '#',[0x25] = '$',[0x2E] = '%',[0x36] = '^',[0x3D] = '&',
    [0x3E] = '*',[0x46] = '(',[0x45] = ')',[0x4E] = '_',[0x55] = '+',[0x0E] = '~',
    [0x54] = '{',[0x5B] = '}',[0x5D] = '|',[0x4C] = ':',[0x52] = '"',
    [0x41] = '<',[0x49] = '>',[0x4A] = '?'
};

static int ps2_state = 0, ps2_bit = 0, ps2_lastclk = 1;
static unsigned char ps2_byte;
static int ps2_shift = 0, ps2_caps = 0, ps2_break = 0, ps2_ext = 0;

static void ps2_decode(unsigned char sc) {
    if (sc == 0xE0) { ps2_ext = 1; return; }
    if (sc == 0xF0) { ps2_break = 1; return; }
    int ext = ps2_ext, brk = ps2_break; ps2_ext = 0; ps2_break = 0;
    if (sc == 0x12) { ps2_shift = !brk; return; }
    if (sc == 0x59) { ps2_shift = !brk; return; }
    if (sc == 0x58) { if (!brk) ps2_caps = !ps2_caps; return; }
    if (ext) return;
    if (brk) return;
    int ch = kbase[sc];
    if (ch == 0) { if (ps2_shift) ch = kshift[sc]; if (ch == 0) return; }
    if (ch >= 'a' && ch <= 'z') { if ((ps2_shift != 0) != (ps2_caps != 0)) ch -= 32; }
    else if (ps2_shift && kshift[sc]) ch = kshift[sc];
    if (ch == '\n') { putch('\n', 7); inbuf[inlen] = 0; run_cmd(inbuf); inlen = 0; }
    else if (ch == '\b') { if (inlen > 0) { inlen--; putch('\b', 7); } }
    else { putch(ch, 7); if (inlen < SCRW - 1) inbuf[inlen++] = (char)ch; }
}

static void ps2_poll(void) {
    unsigned gp = GPIO_IN;
    int clk = gp & 1, data = (gp >> 2) & 1;
    int fall = (ps2_lastclk == 1 && clk == 0);
    ps2_lastclk = clk;
    if (!fall) return;
    switch (ps2_state) {
      case 0: if (data == 0) { ps2_state = 1; ps2_bit = 0; ps2_byte = 0; } break;
      case 1: if (data) ps2_byte |= (unsigned char)(1 << ps2_bit); ps2_bit++;
              if (ps2_bit == 8) ps2_state = 2; break;
      case 2: ps2_state = 3; break;
      default: { unsigned char b = ps2_byte; ps2_state = 0; ps2_decode(b); } break;
    }
}

/* ---------------- commands ---------------- */
static const char *const CMDS[] = {
    "HELP     show commands","CLS      clear screen","VER      version",
    "ECHO s   print text","PIN      pin map","MEM      memory info", 0 };
static void run_cmd(const char *raw) {
    int i = 0; while (is_space(raw[i])) i++;
    const char *s = raw + i;
    if (starts_ci(s, "CLS")) { for (int r = 0; r < SCRH; r++) for (int c = 0; c < SCRW; c++) { screen[r][c] = ' '; col[r][c] = 7; } crow = 0; ccol = 0; mark_dirty(); return; }
    if (starts_ci(s, "VER")) { puts_c("NodeMCU PC  BIOS v1.1 (strict CPU + VGA)", 6); putch('\n', 7); return; }
    if (starts_ci(s, "HELP")) { for (i = 0; CMDS[i]; i++) { puts_c(CMDS[i], 3); putch('\n', 7); } return; }
    if (starts_ci(s, "PIN")) { puts_c("GPIO13 R  GPIO14 G  GPIO15 B", 6);
        puts_c("GPIO5 HS GPIO4 VS GPIO0/2 KB", 6); putch('\n', 7); return; }
    if (starts_ci(s, "MEM")) { puts_c("DRAM 96K  IRAM 64K  VGA 256x192x8", 5); putch('\n', 7); return; }
    if (starts_ci(s, "ECHO")) { const char *p = s + 4; while (is_space(*p)) p++; puts_c(p, 3); putch('\n', 7); return; }
    if (*s == 0) return;
    puts_c("Bad command: ", 1); puts_c(s, 1); putch('\n', 7);
}
static void prompt(void) { inlen = 0; puts_c("NODMCU> ", 7); }

static void hook(int line) { (void)line; render_step(); ps2_poll(); }

int main(void) {
    vga_width = 320;
    vga_height = 240;
    for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) vga_fb[y][x] = 0;
    for (int y = 0; y < SCRH; y++) for (int x = 0; x < SCRW; x++) { screen[y][x] = ' '; col[y][x] = 7; }
    crow = 0; ccol = 0;

    puts_c("NodeMCU PC  BIOS  v1.1", 7);            putch('\n', 7);
    puts_c("ESP8266 @80MHz  VGA 8-COLOR", 7);       putch('\n', 7);
    puts_c("PS/2 KEYBOARD ....... OK", 7);          putch('\n', 7);
    puts_c("INTERNAL FLASH ...... OK", 7);          putch('\n', 7);
    puts_c("SYSTEM READY.", 2);                     putch('\n', 7);
    prompt();

    vga_hook = hook;
    int blink = 0;
    for (;;) {
        if (++blink >= 30) { blink = 0; cur_on = !cur_on; blit_cell(crow, ccol); }
        vga_present();
    }
    return 0;
}
