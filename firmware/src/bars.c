/* NodeMCU PC — VGA bring-up firmware (bare-metal, no SDK).
 * 8 vertical colour bars with a moving white block, output via the shared vga
 * module (valid VGA 640x480@60 timing). */
#include "vga.h"

static unsigned char basepx(int x, int y) {
    if (x < 8 || x >= 312 || y < 8 || y >= 232) return 0;   /* black border */
    return (unsigned char)((x >> 5) & 7);                   /* 32-px bars */
}

int main(void) {
    vga_width = 320;
    vga_height = 240;
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 320; x++)
            vga_fb[y][x] = basepx(x, y);

    int frame = 0, prev = -8;
    for (;;) {
        for (int y = 100; y < 108; y++)
            for (int k = 0; k < 8; k++) {
                int ox = prev + k, nx = frame + k;
                if (ox >= 0 && ox < 320) vga_fb[y][ox] = basepx(ox, y);
                if (nx >= 0 && nx < 320) vga_fb[y][nx] = 7;
            }
        prev = frame;
        vga_present();
        frame += 2;
        if (frame >= 288) frame = 0;
    }
    return 0;
}
