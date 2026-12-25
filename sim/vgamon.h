/* Strict VGA monitor model (independent of the ESP8266 firmware).
 *
 * This is a *signal-level* monitor: it runs on its own pixel clock and samples
 * the RGB + HSYNC/VSYNC pins once per pixel, exactly like a real "most basic"
 * VGA monitor (fixed 640x480@60 mode).  It locks only when the incoming sync
 * timing is within range; otherwise it reports UNLOCKED (real monitors show
 * "out of range"/rolling).
 *
 * The firmware (device under test) is developed separately; this module only
 * consumes the raw pin signal it produces. */
#ifndef VGAMON_H
#define VGAMON_H
#include <stdint.h>

void      vgamon_reset(void);
void      vgamon_set_enabled(int on);
void      vgamon_set_cpu_hz(uint32_t hz);   /* CPU clock (default 80 MHz) */
uint32_t  vgamon_cpu_hz(void);
void      vgamon_advance(uint32_t gpio);   /* call once per CPU cycle */
uint8_t  *vgamon_fb(void);                 /* 640x480 colour-index frame */
int       vgamon_locked(void);
uint32_t  vgamon_hfreq(void);              /* measured, Hz */
uint32_t  vgamon_vfreq(void);
uint32_t  vgamon_vlines(void);
uint32_t  vgamon_hticks(void);             /* measured horizontal period (pixels) */
int       vgamon_width(void);              /* 640 */
int       vgamon_height(void);             /* 480 */
#endif
