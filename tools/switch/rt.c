// The glue between tools/tr_check.c (memory model, BIOS calls, DMA, mGBA trace replay) and rom2c.py's functions.
#include "rt.h"

struct Cpu gCpu;
void gba_seen(u32 r0) { (void)r0; }
void gba_map_build(void) {}
extern const struct Entry gEntries[];
extern const int gNumEntries;
struct GbaCpu { u32 r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, sp, lr, N, Z, C, V; };
extern struct GbaCpu gba_cpu;  // tr_check.c's registers, same order
void tr_bad(const char *fmt, u32 v);

static const struct Entry *find(u32 a)
{
    int lo = 0, hi = gNumEntries - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (gEntries[m].addr == a)
            return &gEntries[m];
        if (gEntries[m].addr < a)
            lo = m + 1;
        else
            hi = m - 1;
    }
    return 0;
}

void gstate_bad(u32 a) { tr_bad("no code at %08X", a); }

#define MIXER_ONLY
#include "mixer.h"

void gstate_run(u32 a)
{
    if ((a & ~1u) == 0x03006D18) {
        sound_mix();
        return;
    }
    if ((a & ~1u) == 0x081339C8) {  // __umul3232H32's ARM half
        gCpu.r[0] = (u32)((u64)gCpu.r[0] * gCpu.r[1] >> 32);
        gCpu.r[15] = gCpu.r[14];
        return;
    }
    const struct Entry *f = find(a & ~1u);
    if (!f)
        gstate_bad(a);
    f->fn(f->off);
}

static u32 sStart;

// a call as tr_check makes it: its registers in, run until the code returns to the caller's lr
static void run(void)
{
    u32 *g = &gba_cpu.r0, ret, i;
    for (i = 0; i < 13; i++)
        gCpu.r[i] = g[i];
    gCpu.r[13] = g[13], gCpu.r[14] = ret = g[14];
    gCpu.n = gba_cpu.N, gCpu.z = gba_cpu.Z, gCpu.c = gba_cpu.C, gCpu.v = gba_cpu.V;
    gCpu.r[15] = sStart;
    do
        gstate_run(gCpu.r[15]);
    while ((gCpu.r[15] ^ ret) & ~1u);
    for (i = 0; i < 14; i++)
        g[i] = gCpu.r[i];
}

typedef void (*tr_fn)(void);
tr_fn tr_lookup(u32 a)
{
    if (!find(a))
        return 0;
    sStart = a;
    return run;
}
const char *tr_name(u32 a)
{
    static char s[16];
    static const char hex[] = "0123456789ABCDEF";
    int i;
    for (i = 0; i < 8; i++)
        s[i] = hex[a >> (28 - 4 * i) & 15];
    return s;
}
