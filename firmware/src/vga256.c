/* VGA test-pattern firmware (bare-metal ESP8266) using the shared vga module.
 * 256x192, 8 vertical colour bars + white border.  Valid VGA 640x480@60 timing
 * (see vga.c). */
#include "vga.h"

int main(void) {
    vga_width = 256;
    vga_height = 192;
    for (int y = 0; y < vga_height; y++)
        for (int x = 0; x < vga_width; x++) {
            unsigned c = (unsigned)(x / 32) & 7;
            if (x < 1 || x >= vga_width - 1 || y < 1 || y >= vga_height - 1) c = 7;
            vga_fb[y][x] = (unsigned char)c;
        }
    for (;;) vga_present();
    return 0;
}
