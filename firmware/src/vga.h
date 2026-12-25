/* Shared VGA output module (bare-metal ESP8266).
 *
 * Owns a color-index framebuffer and outputs it with espvgax2-style timing:
 * negative sync, ~31.25kHz line (2560 cycles @80MHz), 525 lines/frame, VSYNC
 * negative on lines 490..492.  Each framebuffer row is shown on two scanlines.
 *
 * Pin map (this project's hardware design): GPIO13/14/15 = R/G/B,
 * HSYNC=GPIO5, VSYNC=GPIO4.
 *
 * A firmware fills vga_fb[] and calls vga_present() to output one frame.
 * Firmware logic that must run "for free" sets vga_hook (called once per
 * scanline) so it executes inside the horizontal/vertical blanking slack. */
#ifndef VGA_H
#define VGA_H

#define VGA_MAXW 320
#define VGA_MAXH 240

extern unsigned char vga_fb[VGA_MAXH][VGA_MAXW];  /* color index 0..7 */
extern int vga_width;                             /* 256 or 320 (multiple of 4) */
extern int vga_height;                            /* <= 240 */
extern void (*vga_hook)(int line);                /* per-scanline hook (or 0) */

void vga_present(void);                           /* output exactly one frame */

#endif
