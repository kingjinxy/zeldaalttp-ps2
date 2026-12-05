// Check of scale.h against the two steps done literally, at every size the layouts use:
//   gcc -O2 -Wall tools/switch/scale_test.c -o /tmp/scale_test -lm && /tmp/scale_test
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scale.h"

static uint32_t src[160 * 240], out[1920 * 1080];

int main(void)
{
    static const int players[] = { 1, 2, 4, 8 };
    int r, p, i, x, y, c, bad = 0;
    for (i = 0; i < 160 * 240; i++)
        src[i] = (uint32_t)rand() | 0xFF000000u;
    for (r = 720; r <= 1080; r += 360)
        for (p = 0; p < 4; p++) {
            int px, py, w, h, n, worst = 0;
            place(players[p], 0, r * 16 / 9, r, &px, &py, &w, &h);
            n = (2 * w + 240) / 480;
            if (n < 2)
                n = 2;
            memset(out, 0, sizeof out);  // in two halves, as the port does
            scale(out, w, w, h, src, 240, 0, h / 2);
            scale(out, w, w, h, src, 240, h / 2, h);
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++) {
                    double u = fmin(fmax((x + 0.5) * 240 * n / w - 0.5, 0), 240 * n - 1);
                    double v = fmin(fmax((y + 0.5) * 160 * n / h - 0.5, 0), 160 * n - 1);
                    int x0 = u, y0 = v, x1 = x0 + (x0 < 240 * n - 1), y1 = y0 + (y0 < 160 * n - 1);
                    for (c = 0; c < 24; c += 8) {
#define E(X, Y) (double)(src[(Y) / n * 240 + (X) / n] >> c & 255)  // the enlarged picture's pixel
                        double want = (E(x0, y0) * (x0 + 1 - u) + E(x1, y0) * (u - x0)) * (y0 + 1 - v) +
                                      (E(x0, y1) * (x0 + 1 - u) + E(x1, y1) * (u - x0)) * (v - y0);
                        int d = abs((int)(out[y * w + x] >> c & 255) - (int)lround(want));
                        if (d > worst)
                            worst = d;
                    }
                }
            printf("%dp, %d players: %dx%d, prescale %d, largest difference %d\n", r, players[p], w, h, n, worst);
            bad |= worst > 3;  // 8-bit weights, rounded after each axis
        }
    // blocklinear: every byte of the linear picture must be where the layout's address formula says
    for (r = 720; r <= 1080; r += 360) {
        static uint8_t lin[1920 * 4 * 1088], blk[1920 * 4 * 1152];
        int stride = r * 16 / 9 * 4, rows = (r + 7) / 8, wrong = 0;
        for (i = 0; i < stride * rows * 8; i++)
            lin[i] = rand();
        blocklinear(blk, lin, stride, 0, rows / 2);
        blocklinear(blk, lin, stride, rows / 2, rows);
        for (y = 0; y < r; y++)
            for (x = 0; x < stride; x++) {
                // within a GOB, offset bits 8..0 are x5 y2 y1 x4 y0 x3 x2 x1 x0
                int gob = ((y / 128 * (stride / 64) + x / 64) * 16 + y / 8 % 16) * 512;
                int off = (x & 15) | (y & 1) << 4 | (x >> 4 & 1) << 5 | (y >> 1 & 3) << 6 | (x >> 5 & 1) << 8;
                wrong += blk[gob + off] != lin[y * stride + x];
            }
        printf("%dp block-linear: %d bytes wrong\n", r, wrong);
        bad |= wrong;
    }
    puts(bad ? "FAIL" : "OK");
    return bad;
}
