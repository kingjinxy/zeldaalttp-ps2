// "Sharp bilinear" scaling of a 240x160 picture to w x h: enlarge by a whole number n (the scale rounded, halves up; at least 2) by
// nearest neighbour, then to the final size bilinearly. Done in one pass: each output column or row comes from at most
// two source ones. Also the screens' places on a W x H display. Plain C, shared by nx.h and scale_test.c.
#include <stdint.h>
#include <string.h>

typedef struct {
    uint8_t a, b;  // source pixels
    uint16_t w;    // b's weight of 256
} Tap;

static void taps(Tap *t, int out, int src, int n)
{
    int i;
    for (i = 0; i < out; i++) {
        int64_t u = (int64_t)(2 * i + 1) * src * n * 128 / out - 128;  // place in the enlarged picture, in 256ths
        int k, last = src * n - 1;
        if (u < 0)
            u = 0;
        if (u > (int64_t)last * 256)
            u = (int64_t)last * 256;
        k = u >> 8;
        t[i].a = k / n;
        t[i].b = (k < last ? k + 1 : k) / n;
        t[i].w = t[i].a == t[i].b ? 0 : u & 255;
        if (!t[i].w)
            t[i].b = t[i].a;
    }
}

static uint32_t mix(uint32_t a, uint32_t b, uint32_t w)  // R, G, B (and alpha), two at a time
{
    uint32_t lo = ((a & 0xFF00FF) * (256 - w) + (b & 0xFF00FF) * w + 0x800080) >> 8;
    uint32_t hi = ((a >> 8) & 0xFF00FF) * (256 - w) + ((b >> 8) & 0xFF00FF) * w + 0x800080;
    return (lo & 0xFF00FF) | (hi & 0xFF00FF00u);
}

// src: 160 rows of 240 pixels, srcStride apart; to: w x h pixels (w <= 1920, h <= 1080), stride apart. Only rows y0 up to
// y1 are written, so that two threads can share a picture.
static void scale(uint32_t *to, int stride, int w, int h, const uint32_t *src, int srcStride, int y0, int y1)
{
    Tap tx[1920], ty[1080];
    uint32_t row[240];
    int x, y;
    int sn = (2 * w + 240) / 480;  // w / 240 rounded, halves up
    if (sn < 2)  // 1 would be plain bilinear: blurry
        sn = 2;
    taps(tx, w, 240, sn);
    taps(ty, h, 160, sn);
    for (y = y0, to += y0 * stride; y < y1; y++, to += stride) {
        const uint32_t *a = src + ty[y].a * srcStride, *b = src + ty[y].b * srcStride;
        if (y > y0 && !memcmp(&ty[y], &ty[y - 1], sizeof(Tap))) {
            memcpy(to, to - stride, w * 4);
            continue;
        }
        if (ty[y].w) {
            for (x = 0; x < 240; x++)
                row[x] = mix(a[x], b[x], ty[y].w);
            a = row;
        }
        for (x = 0; x < w; x++)
            to[x] = (tx[x].w ? mix(a[tx[x].a], a[tx[x].b], tx[x].w) : a[tx[x].a]) | 0xFF000000u;
    }
}

// The display's block-linear layout (as libnx's framebuffer.c sets it up): 512-byte GOBs of 64 bytes x 8 rows, stacked 16
// high into blocks, blocks left to right then top to bottom. A GOB is 32 runs of 16 bytes: run i holds row
// (i >> 1 & 6) | (i & 1), byte (i << 3 & 16) | (i << 1 & 32). stride: the linear picture's bytes a row, a multiple of 64;
// out holds a whole number of blocks. Converts GOB rows from..to-1 (of (height + 7) / 8), so threads can share it.
static void blocklinear(uint8_t *out, const uint8_t *in, int stride, int from, int to)
{
    int g, x, i, blocks = stride / 64;
    for (g = from; g < to; g++)
        for (x = 0; x < blocks; x++) {
            uint8_t *gob = out + (size_t)((g / 16 * blocks + x) * 16 + g % 16) * 512;
            const uint8_t *src = in + (size_t)g * 8 * stride + x * 64;
            for (i = 0; i < 32; i++)
                memcpy(gob + i * 16, src + ((i >> 1 & 6) | (i & 1)) * stride + ((i << 3 & 16) | (i << 1 & 32)), 16);
        }
}

// Where player i's screen goes among n on a W x H display: 1 full, 2 side by side, 3-4 2x2, 5-8 3x3 around an empty
// centre. All are as large as fits at 3:2 with black lines between them (4 pixels at 1080p, 3 at 720p), and the block of them is centred.
static void place(int n, int i, int W, int H, int *x, int *y, int *w, int *h)
{
    int gap = (H * 4 + 540) / 1080;
    int cols = n == 1 ? 1 : n <= 4 ? 2 : 3, rows = n <= 2 ? 1 : cols;
    int cw = (W - (cols - 1) * gap) / cols, ch = (H - (rows - 1) * gap) / rows;
    int c = n > 4 && i >= 4 ? i + 1 : i;
    if (cw * 2 <= ch * 3)
        *w = cw, *h = (cw * 2 + 1) / 3;
    else
        *h = ch, *w = ch * 3 / 2;
    *x = (W - cols * *w - (cols - 1) * gap) / 2 + c % cols * (*w + gap);
    *y = (H - rows * *h - (rows - 1) * gap) / 2 + c / cols * (*h + gap);
}
