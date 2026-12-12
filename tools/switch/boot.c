// Switch experiment: boots the translated game (rom2c.py) on the PC, one or two linked players, no sound. The hardware is the PS2
// port's (src/ps2/bios.c, io.c, frame.c, glue/arm_ports.c) written against a GBA memory of its own instead of mapped
// addresses; frames are drawn by the vendored mGBA software renderer.
//   boot ROM FRAMES [--players N] [--one-world 1] [--inputs0 FILE] [--inputs1..7 FILE] [--inputs FILE] [--lag FILE] [--shot N,N,...] [--out DIR]
// FILE formats and frame numbers (game frames) as src/ps2/input.c.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#ifndef __SWITCH__
#include <ucontext.h>
#endif
#include <mgba/internal/gba/renderers/video-software.h>
#undef ROR  // mGBA's, for the renderer headers; auto.h has its own
#include "rt.h"
#ifdef __SWITCH__
#define u64 nx_u64  // libnx's 64-bit types are long, auto.h's long long
#define s64 nx_s64
#include <switch.h>
#undef u64
#undef s64
#endif
int ps2_view_w = 240, ps2_view_h = 160;  // the vendored renderer's view size (src/ps2/video.c)

extern const struct Entry gEntries[];
extern const int gNumEntries;
struct Cpu gCpu;

#define MAX_LINES 4096
static u8 rom[0x1000000], junk[64];
static struct Gba {
    u8 G_ewram[0x40000], G_iwram[0x8000], G_io[0x400], G_pal[0x400], G_vram[0x18000], G_oam[0x400], eeprom[8192];
    u32 eepromAt;
    u8 moved[0x1000];  // 0x04001000: the arrays the port moves out of the GBA's RAM (tools/ps2/moved.py)
    struct Cpu cpu;  // while another one runs
    struct GBAVideoSoftwareRenderer renderer;
    color_t pixels[256 * 160];
#ifndef __SWITCH__
    ucontext_t ctx;
#endif
    int dirty;  // the EEPROM changed
    int nIn, in;
    u16 held;
    u32 inFrame[MAX_LINES];
    u16 inKeys[MAX_LINES];
} sGba[8], *G = sGba;  // G: the running one
static int sPlayers = 1, sGames = 1, sOneWorld, sPeek = -1, sShared, sHolder;
#define ewram G->G_ewram
#define iwram G->G_iwram
#define io G->G_io
#define pal G->G_pal
#define vram G->G_vram
#define oam G->G_oam
#define eeprom G->eeprom
#define sEepromAt G->eepromAt
#define IO16(o) (*(u16 *)(io + (o)))
#define IO32(o) (*(u32 *)(io + (o)))

static u32 sFrame, sFrames, sWild;
static double sRenderTime, sGameTime, sStart;

#ifdef __SWITCH__
static void log_flush(void);  // nx.h: the log is written by a thread, which the abort would cut off
#endif

static void die(const char *fmt, u32 v)
{
    fprintf(stderr, "frame %u: ", sFrame);
    fprintf(stderr, fmt, v);
    fprintf(stderr, " (r0 %08x lr %08x sp %08x)\n", gCpu.r[0], gCpu.r[14], gCpu.r[13]);
#ifdef __SWITCH__
    fflush(stderr);
    log_flush();
    svcBreak(BreakReason_Panic, 0, 0);  // shortcut: from a game thread no screen of its own; the log has the reason
#endif
    exit(1);
}

// ---- memory ----------------------------------------------------------------------------------------------------------

static u8 *peek(u32 a);

static u8 *mem(u32 a)
{
    u8 *p;
    if (sPeek >= 0 && (p = peek(a)))
        return p;
    switch (a >> 24) {
    case 2: return ewram + (a & 0x3FFFF);
    case 3: return iwram + (a & 0x7FFF);
    case 4:
        if ((a & 0xFFFFFF) < 0x400)
            return io + (a & 0x3FF);
        if ((a & 0xFFFFFF) - 0x1000 < 0x1000)
            return G->moved + (a & 0xFFF);
        break;
    case 5: return pal + (a & 0x3FF);
    case 6: a &= 0x1FFFF; return vram + (a >= 0x18000 ? a - 0x8000 : a);
    case 7: return oam + (a & 0x3FF);
    case 8: case 9: return rom + (a & 0xFFFFFF);
    case 0x0D: memset(junk, 0, sizeof junk); junk[0] = 1; return junk;  // the EEPROM's ready bit
    }
    if (a >= 0x4000 && sWild++ < 16)
        fprintf(stderr, "frame %u: access to %08x (lr %08x)\n", sFrame, a, gCpu.r[14]);
    memset(junk, 0, sizeof junk);  // shortcut: the BIOS area and open bus read as zeros
    return junk;
}

void *tr_ptr(u32 a, int write)
{
    (void)write;
    if (a == 0x04000006)  // VCOUNT: a line further on each read, as io.c
        IO16(6) = (IO16(6) + 1) % 228;
    if (a - 0x04000128 < 2 && sPlayers > 1) {  // SIOCNT: the status bits are the cable's (link.c)
        int i = sPeek >= 0 ? sPeek : sShared ? sHolder : G - sGba;  // the player whose bytes are in place
        u16 *cnt = (u16 *)mem(0x04000128);
        *cnt = (*cnt & ~0x7C) | 8 | (i ? 4 : 0) | (i & 3) << 4;  // two ID bits: bit 6 is the error flag
    }
    return mem(a);
}

static void psg_write(u32 o, u32 size);

// ---- DMA and EEPROM (io.c) -------------------------------------------------------------------------------------------

static u16 rd16(u32 a) { return *(u16 *)mem(a); }

static void dma_run(int n)
{
    u32 base = 0xB0 + 12 * n, ctl = IO16(base + 10), src = IO32(base), dst = IO32(base + 4);
    u32 count = IO16(base + 8), wide = ctl & 0x400, step = wide ? 4 : 2, i;
    int dstep = ((ctl >> 5) & 3) == 1 ? -(int)step : ((ctl >> 5) & 3) == 2 ? 0 : (int)step;
    int sstep = ((ctl >> 7) & 3) == 1 ? -(int)step : ((ctl >> 7) & 3) == 2 ? 0 : (int)step;
    if (dst >> 24 == 0x0D) {  // an EEPROM command
        u32 addr = 0, abits;
        if (count >= 9 && (rd16(src) & 1)) {
            abits = (rd16(src + 2) & 1) ? count - 3 : count - 67;
            if (abits == 6 || abits == 14) {
                for (i = 0; i < abits; i++)
                    addr = addr << 1 | (rd16(src + 4 + 2 * i) & 1);
                addr = (addr & 0x3FF) * 8;
                if (rd16(src + 2) & 1)
                    sEepromAt = addr;
                else
                    for (i = 0; i < 64; i++) {
                        u8 *b = &eeprom[addr + i / 8], m = 0x80 >> (i % 8);
                        *b = (rd16(src + 2 * (2 + abits + i)) & 1) ? (*b | m) : (*b & ~m);
                        G->dirty = 1;
                    }
            }
        }
    } else if (src >> 24 == 0x0D) {
        for (i = 0; i < count; i++)
            *(u16 *)mem(dst + 2 * i) = i < 4 ? 0 : (eeprom[sEepromAt + (i - 4) / 8] >> (7 - (i - 4) % 8)) & 1;
    } else {
        if (!count)
            count = n == 3 ? 0x10000 : 0x4000;
        for (; count; count--, src += sstep, dst += dstep) {
            if (wide)
                *(u32 *)mem(dst & ~3u) = *(u32 *)mem(src & ~3u);
            else
                *(u16 *)mem(dst & ~1u) = *(u16 *)mem(src & ~1u);
        }
    }
    if (!(ctl & 0x200))
        IO16(base + 10) = ctl & ~0x8000;
}

static void dma_check(u32 timing)
{
    int n;
    for (n = 0; n < 4; n++) {
        u16 ctl = IO16(0xB0 + 12 * n + 10);
        if ((ctl & 0x8000) && ((ctl >> 12) & 3) == timing)
            dma_run(n);
    }
}

void tr_write(u32 a, u32 v, int size)
{
    u32 o = a - 0x04000000u;
    if (a >> 24 == 8 || a >> 24 == 9 || a < 0x02000000u)  // ROM and BIOS area: the GBA ignores the store
        return;
    u16 oldIF = IO16(0x202);
    u8 *p = mem(a & ~(u32)(size - 1));
    if (size == 1)
        *p = v;
    else if (size == 2)
        *(u16 *)p = v;
    else
        *(u32 *)p = v;
    if (o < 0x400) {
        if (o <= 0x203 && o + size > 0x202)  // IF: writing 1 clears the bit
            IO16(0x202) = oldIF & ~IO16(0x202);
        if (o + size > 0x60 && o < 0xA0 && G == sGba && sHolder == 0)
            psg_write(o, size);
        dma_check(0);
    }
}

// ---- calls into the game ---------------------------------------------------------------------------------------------

#define MAGIC 0xFFFFFFF0u

static u32 call3(u32 addr, u32 a0, u32 a1, u32 a2)
{
    struct Cpu save = gCpu;
    u32 r;
    gCpu.r[0] = a0, gCpu.r[1] = a1, gCpu.r[2] = a2, gCpu.r[14] = MAGIC | 1, gCpu.r[15] = addr;
    do
        gstate_run(gCpu.r[15]);
    while ((gCpu.r[15] | 1) != (MAGIC | 1));
    r = gCpu.r[0];
    gCpu = save;
    return r;
}

#define LINK 0x02030790u  // the game's link state (link.c)

static u32 call(u32 addr, u32 a0, u32 a1) { return call3(addr, a0, a1, 0); }

static u32 sHandlers[9];  // entity handlers by type, filled in main()
static u32 sDelete, sAfterList1, sAfterAll;

#include "handlers.h"  // boot.sh: addresses of the functions the ports call, from the ELF

// ---- the ARM routines the game runs from RAM (glue/arm_ports.c) ------------------------------------------------------

static void arm_collide(void)  // sub_080007C4
{
    u32 head = R32(0x02016D50), n = head;
    do {
        u32 cnt = R8(n + 12), a = R32(n + 8), af = a ? R8(a + 60) : 0, p = n + 16;
        if (cnt && (af & 0x80))
            for (; cnt; cnt--, p += 4) {
                u32 b = R32(p), bf = R8(b + 60);
                struct Cpu save;
                u32 hit;
                if (bf < 0x80)
                    continue;
                if (!((bf | af) & 0x40)) {
                    if (R8(b + 67) && R8(a + 8) == 1)
                        continue;
                    if (R8(a + 61) || R8(b + 61))
                        continue;
                }
                save = gCpu;
                gCpu.r[4] = a, gCpu.r[5] = b;
                hit = call(0x08000448, gCpu.r[0], gCpu.r[1]);
                gCpu = save;
                if (hit) {
                    W8(b + 65, R8(a + 64) | 0x80);
                    W32(b + 76, a);
                    W8(a + 65, R8(b + 64) | 0x80);
                    W32(a + 76, b);
                }
            }
        n = R32(n + 4);
    } while (n != head);
}

// Players 5-8 (more than the game's four): a Link's kind is 2 * form and its mask comes from a table of four
// (0x08004FC8), so they get code bytes as a mask and kinds that belong to other objects. Their Links take the kind and
// mask of players 1-4 (form & 3) instead; the two Links of a slot (1 and 5, ...) are matched by hand.
// shortcut: items used by players 5-8 keep their own kind; give them the slot too if they don't hit or get hit
static void arm_near(u32 e)  // sub_080008A8
{
    u32 count = 0;
    if (R8(e + 0x3C) >= 0x80) {
        int link = R8(e + 8) == 1, form = R8(e + 10);
        u32 mask, fl = R16(e + 0x50);
        if (link && form >= 4) {
            W8(e + 0x3C, 0x80 | (form & 3) << 1);
            W16(e + 0x5C, R16(0x08004FC8 + 2 * (form & 3)));
        }
        mask = R16(e + 0x5C);
        u16 x = R16(e + 0x32) + 0x38, y = R16(e + 0x36) + 0x38;
        u32 head = R32(0x02016D50), n = head;
        do {
            u32 o = R32(n + 8);
            int other = o && link && R8(o + 8) == 1 && R8(o + 10) != form && (R8(o + 10) & 3) == (form & 3);
            if (o && R8(o + 0x3C) >= 0x80 && ((R32(0x08137B10 + 4 * (R8(o + 0x3C) & 15)) & mask) || other) &&
                (u16)(x - R16(o + 0x32)) < 0x71 && (u16)(y - R16(o + 0x36)) < 0x71 && ((fl & R16(o + 0x50)) >> 14) &&
                o != e) {
                count++;
                if (R8(n + 12) < 0x20) {
                    W32(n + 0x10 + R8(n + 12) * 4, e);
                    W8(n + 12, R8(n + 12) + 1);
                }
            }
            n = R32(n + 4);
        } while (n != head);
    }
    if (R8(e + 8) == 3)
        W8(e + 0x6B, count);
}

static void arm_tilemap(u32 dst, u32 src)  // sub_08008FA4
{
    u32 c = 0x03000450;
    u32 x0 = R16(c + 32) - R16(c + 24), x1 = x0 + R16(c + 28), y0 = R16(c + 34) - R16(c + 26), y1 = y0 + R16(c + 30);
    u32 col, row, i, rows;
    x1 >>= 3, x0 >>= 3, y0 >>= 3, y1 >>= 3;
    if (x0 >= 1)
        x0--, x1--;
    if (y0 >= 2)
        y0 -= 2, y1 -= 2;
    col = (x1 & 31) * 2, row = (y1 & 31) * 2;
    src += (x0 + y0 * 128) * 2;
    for (rows = 24; rows; rows--, row = (row + 2) & 62, src += 256) {
        u32 line = dst + row * 32, o = col;
        if (src & 2) {
            W16(line + o, R16(src));
            o = (o + 2) & 60;
            for (i = 0; i < 15; i++, o = (o + 4) & 60)
                W32(line + (o & ~3u), R32(src + 2 + 4 * i));
            W16(line + o, R16(src + 62));
        } else {
            for (i = 0; i < 16; i++, o = (o + 4) & 60)
                W32(line + (o & ~3u), R32(src + 4 * i));
        }
    }
}


static void update_entities(void)
{
    u32 list;
    W16(0x0300020A, R16(0x03000208));
    W16(0x03000208, 0);
    for (list = 0x03005960; list < 0x030059A0; list += 8) {
        u32 e = R32(list + 4);
        while (e != list) {
            u32 t = R8(e + 8);
            W32(0x0300044C, e);
            call(t < 9 && sHandlers[t] ? sHandlers[t] : sDelete, e, 0);
            if (R32(0x0300044C) == e)
                arm_near(e);
            e = R32(R32(0x0300044C) + 4);
        }
        if (list == 0x03005968)
            call(sAfterList1, 0, 0);
    }
    call(sAfterAll, 0, 0);
    W16(0x0300020A, 0);
}

#include "mixer.h"

// code addresses that aren't translated Thumb: the IWRAM copies and the ARM routines. Returns 1 if a port ran
static int port(u32 a)
{
    switch (a & ~1u) {
    case 0x081339C8: gCpu.r[0] = (u32)((u64)gCpu.r[0] * gCpu.r[1] >> 32); return 1;  // __umul3232H32's ARM half
    case 0x03000E40: case 0x080007C4: arm_collide(); return 1;
    case 0x03005AE0: case 0x080008A8: arm_near(gCpu.r[0]); return 1;
    case 0x03000530: case 0x08008FA4: arm_tilemap(gCpu.r[0], gCpu.r[1]); return 1;
    case 0x03006740: case 0x0800023C: case 0x08137AFC: case 0x08137B00: update_entities(); return 1;
    case 0x02030950: {  // the copy of 0x08000318, which returns "a link packet arrived"
        u32 t = R32(LINK + 0x28);
        gCpu.r[0] = R8(LINK + 5);
        W32(LINK + 0x28, R32(LINK + 0x2C));
        W32(LINK + 0x2C, t);
        W8(LINK + 5, 0);
        return 1;
    }
    }
    if ((a & ~1u) >= 0x03000000 && (a & ~1u) < 0x03008000) {  // other IWRAM code: the sound mixer
        static u32 seen[8];
        int i;
        for (i = 0; i < 8 && seen[i] && seen[i] != a; i++)
            ;
        if (i < 8 && !seen[i])
            seen[i] = a, fprintf(stderr, "frame %u: RAM code at %08x skipped\n", sFrame, a);
        return 1;
    }
    return 0;
}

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

void gstate_run(u32 a)
{
    const struct Entry *f;
    if ((a & ~1u) == 0x087E0020) {  // portrom.py's mode table entry (src/fs_only.c): start Four Swords
        gCpu.r[15] = 0x08030E0C | 1;
        a = gCpu.r[15];
    }
    if ((a & ~1u) == 0x03006D18) {
        sound_mix();
        return;
    }
    if (port(a)) {
        gCpu.r[15] = gCpu.r[14];
        return;
    }
    f = find(a & ~1u);
    if (!f)
        die("no code at %08x", a);
    f->fn(f->off);
}

void gstate_bad(u32 a) { die("jump to %08x isn't an entry", a); }

// a direct call of a function that didn't translate
u32 gba_untranslated(const char *name)
{
    u32 a = strtoul(name + 4, 0, 16);  // sub_ADDR
    if (!strncmp(name, "sub_", 4) && port(a)) {
        gCpu.r[15] = gCpu.r[14];
        return 0;
    }
    fprintf(stderr, "untranslated function %s\n", name);
    die("%08x", a);
    return 0;
}

// ---- the changed functions' calls to the port (portrom.py, rom2c.py) -------------------------------------------------

// ---- video -----------------------------------------------------------------------------------------------------------

static void hblank_dma(struct GBAVideoRenderer *r, int y)  // as video.c
{
    int n;
    for (n = 0; n < 4; n++) {
        u32 base = 0xB0 + 12 * n, ctl = IO16(base + 10), count = IO16(base + 8), unit, i, src = IO32(base), dst = IO32(base + 4);
        if ((ctl & 0xB000) != 0xA000 || y == 0 || dst - 0x04000000u >= 0x56 || src < 0x02000000u)
            continue;
        unit = (ctl & 0x400) ? 4 : 2;
        src += (u32)(y - 1) * count * unit * (((ctl >> 7) & 3) == 2 ? 0 : 1);
        for (i = 0; i < count * unit; i += 2) {
            u32 o = dst - 0x04000000u + (((ctl >> 5) & 3) == 2 ? i % unit : i);
            u16 v = *(u16 *)mem(src + (((ctl >> 7) & 3) == 2 ? i % unit : i));
            if (o >= 0x56)
                continue;
            if (y == 160)
                IO16(o) = v;
            else
                r->writeVideoRegister(r, o, v);
        }
    }
}

// Players 5-8's Links: the game gives player f palette 7 + f, but 11-14 hold other sprites' colours. Their own tiles
// (32 from 32 * f) with that palette get Link 1's live palette with another tunic (entries 3-5 dark to light, 7 pale).
// shortcut: temporary colours (orange, white, teal, pink); they follow fades to black by Link 1's white, not to white
extern color_t *(*mgbaObjPalette)(color_t *objPalettes, uint16_t attr2);

static color_t *link_palette(color_t *p, uint16_t attr2)
{
    static const u32 tunic[4][4] = {  // 0xRRGGBB
        { 0x7b3110, 0xd6640c, 0xffac31, 0xffd5a0 }, { 0x6b7488, 0xb4bdcd, 0xffffff, 0xe6eeff },
        { 0x106a6a, 0x20b4a4, 0x62ffee, 0xc5fff6 }, { 0x94295a, 0xe6529c, 0xffa4d5, 0xffd5e8 },
    };
    static color_t own[16];
    int line = attr2 >> 12, f = line - 7, i, sh;
    if (sPlayers <= 4 || f < 4 || f > 7 || (attr2 & 1023) >> 5 != f)
        return p + 16 * line;
    memcpy(own, p + 16 * 7, sizeof own);
    for (i = 0; i < 4; i++) {
        u32 c = tunic[f - 4][i], white = own[14], out = 0;
        c = mColorFrom555((c >> 19 & 31) | (c >> 11 & 31) << 5 | (c >> 3 & 31) << 10);
        for (sh = 0; sh < 32; sh += 8)
            out |= ((c >> sh & 255) * (white >> sh & 255) / 255) << sh;
        own[i < 3 ? 3 + i : 7] = out;
    }
    return own;
}

static void render(void)
{
    struct GBAVideoRenderer *r = &G->renderer.d;
    u32 a;
    int y;
    for (a = 0; a < 0x56; a += 2)
        r->writeVideoRegister(r, a, IO16(a));
    for (a = 0; a < 0x400; a += 2)
        r->writePalette(r, a, *(u16 *)(pal + a));
    for (a = 0; a < 0x200; a++)
        r->writeOAM(r, a);
    r->writeVRAM(r, 0);
    for (y = 0; y < 160; y++) {
        hblank_dma(r, y);
        r->drawScanline(r, y);
    }
    hblank_dma(r, 160);
    r->finishFrame(r);
}

// ---- frames ----------------------------------------------------------------------------------------------------------

static u32 sLagFrame[MAX_LINES], sLagCount[MAX_LINES];
static int sNLag;
static const char *sShots = "", *sOut = ".";

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static u32 sSongs[32], sNSongs, sSongFrames = 900;  // --songs: a jukebox, from frame 600
static void vblank(void)  // frame.c's ps2_vblank_run
{
    u32 h = R32(0x03000B74), done = 0, line, vc;
    IO16(4) |= 1;
    IO16(0x202) |= 1;
    dma_check(1);
    if (h)
        call(h, 0, 0);
    *(u16 *)(iwram + 0x7FF8) |= 1;
    IO16(0x202) &= ~1;
    while ((IO16(0x200) & 4) && (IO16(4) & 0x20) && (line = IO16(4) >> 8) < 160 && !(done & (1u << (line / 8))) &&
           (!done || line > 0)) {
        done |= 1u << (line / 8);
        IO16(6) = line;
        IO16(4) = (IO16(4) & ~1) | 4;
        IO16(0x202) |= 4;
        vc = R32(0x03000B78);
        if (sHolder && (vc & ~1u) == 0x0800B7FC) {  // a view pass: the sound driver is player 1's only (run with
            IO16(4) = 0x28 | (IO16(4) & 7);          // another player's bytes in place it hangs): only its hand-back
            W32(0x03000B78, 0x0800B7A1);
        } else if (vc)
            call(vc, 0, 0);
        IO16(0x202) &= ~4;
        IO16(4) &= ~4;
    }
    IO16(4) |= 1;
}

static void shot(int player)
{
    char name[512];
    FILE *f;
    int x, y;
    snprintf(name, sizeof name, "%s/boot_p%d_%05u.ppm", sOut, player, sFrame);
    if (!(f = fopen(name, "wb")))
        die("can't write the shot of frame %u", sFrame);
    fprintf(f, "P6\n240 160\n255\n");
    for (y = 0; y < 160; y++)
        for (x = 0; x < 240; x++) {
            u32 c = G->pixels[y * 256 + x];
            fputc(c & 0xFF, f), fputc(c >> 8 & 0xFF, f), fputc(c >> 16 & 0xFF, f);
        }
    fclose(f);
}

static int wanted(u32 n)
{
    const char *p = sShots;
    while (*p) {
        char *e;
        if (strtoul(p, &e, 10) == n)
            return 1;
        p = *e ? e + 1 : e;
    }
    return 0;
}

static void co_yield_(int i);

static void frame(void)  // one VBlankIntrWait: this player's frame is done
{
    static int lag[2];
    int i = G - sGba;
    u32 k;
    while (lag[i] < sNLag && sLagFrame[lag[i]] <= sFrame + 1) {
        if (sLagFrame[lag[i]] == sFrame + 1)
            for (k = 0; k < sLagCount[lag[i]]; k++)
                vblank();
        lag[i]++;
    }
    vblank();
    if (G == sGba && sFrame >= 600 && !((sFrame - 600) % sSongFrames) && (sFrame - 600) / sSongFrames < sNSongs) {
        u32 n = sSongs[(sFrame - 600) / sSongFrames], player = R16(0x083C3BBC + 8 * n + 4);
        // the song's music player (gMPlayTable): stopped first, or a song of higher priority keeps playing
        call(0x08134F21, R32(0x083C3A3C + 12 * player), 0);  // MPlayStop
        call(0x08134709, n, 0);                              // m4aSongNumStart
    }
    G->cpu = gCpu;
    co_yield_(G - sGba);
    gCpu = G->cpu;
}

static void vblank(void);
#include "shared.h"

// ---- the link cable (link.c) -----------------------------------------------------------------------------------------

static void serial(const u16 *m)  // sub_0800C7E8, the game's serial interrupt handler, on G
{
    s32 send, recv;
    int k;
    for (k = 0; k < 4; k++)
        *(u16 *)mem(0x04000120 + 2 * k) = m[k];
    W8(LINK + 7, (*(u16 *)mem(0x04000128) >> 6) & 1);
    if (m[0] == 0xFEFE && (s32)R32(LINK + 0x18) > 11) {  // a packet starts
        u32 t = R32(LINK + 0x24);
        W32(LINK + 0x18, (u32)-1);
        W32(LINK + 0x24, R32(LINK + 0x28));
        W32(LINK + 0x28, t);
        if (R8(LINK + 4)) {
            t = R32(LINK + 0x1C);
            W32(LINK + 0x1C, R32(LINK + 0x20));
            W32(LINK + 0x20, t);
            W8(LINK + 4, 0);
            W32(LINK + 0x14, 0);
        }
        W16(0x03007FF8, R16(0x03007FF8) | 0x80);
    }
    send = R32(LINK + 0x14);
    if (send <= 11)
        W16(0x0400012A, R16(R32(LINK + 0x20) + 2 * send));
    if (send <= 12)
        W32(LINK + 0x14, ++send);
    recv = R32(LINK + 0x18);
    if (recv >= 0) {
        for (k = 0; k < 4; k++)
            W16(R32(LINK + 0x24) + 2 * recv + 28 * k, m[k]);
        if (recv == 11)
            W8(LINK + 5, 1);
    }
    if (recv <= 11)
        W32(LINK + 0x18, recv + 1);
    if (R8(LINK + 0)) {
        *(u16 *)mem(0x0400010E) = 0;
        if (send <= 12) {
            *(u16 *)mem(0x04000128) |= 0x80;
            *(u16 *)mem(0x0400010E) = 0xC0;
        }
    }
    W8(LINK + 9, 0);
}

// player i for memory accesses: its own memory, or with the world shared its own bytes over the world
#define SELECT(i) (sShared ? (void)(G = &sGba[0], sPeek = (i) ? (i) : -1) : (void)(G = &sGba[i]))

static void link_exchange(void)
{
    u16 m[4];
    int i, n;
    if (sPlayers < 2)
        return;
    for (n = 0; n < 16; n++) {
        SELECT(0);
        if (!(IO16(0x128) & 0x80))  // did the parent start a transfer?
            break;
        IO16(0x128) &= ~0x80;
        int live = sShared ? sPlayers : sGames;
        for (i = 0; i < 4; i++) {
            if (i >= sPlayers)
                m[i] = 0xFFFF;
            else if (i < live)
                SELECT(i), m[i] = *(u16 *)mem(0x0400012A);
            else
                m[i] = m[0];  // a viewport with no game yet: player 1's words
        }
        for (i = 0; i < live; i++)
            SELECT(i), serial(m);
        SELECT(0);
    }
}

static double now(void);
#include "dsi_level.h"
#ifdef __SWITCH__
#include "nx.h"
#else
static ucontext_t sMain;
static void game(void);
static void co_create(int i)
{
    getcontext(&sGba[i].ctx);
    sGba[i].ctx.uc_stack.ss_size = 8 << 20;
    sGba[i].ctx.uc_stack.ss_sp = malloc(sGba[i].ctx.uc_stack.ss_size);
    sGba[i].ctx.uc_link = 0;
    makecontext(&sGba[i].ctx, game, 0);
}
static void co_run(int i) { swapcontext(&sMain, &sGba[i].ctx); }
static void co_yield_(int i) { swapcontext(&sGba[i].ctx, &sMain); }
#endif

static void game(void)  // a coroutine per player
{
    gCpu = G->cpu;
    for (;;)  // AgbMain returns to switch games, as src/ps2/main.c
        call(0x0800B085, 0, 0);
}

// --mash SEED [--together 1]: a test driver. In the shared world every player gets random keys (a direction held for a
// while, A, B, R now and then; no Start or Select), each its own or all the same; every Link's reach is tracked.
static u32 sMash, sTogether, sRand[8], sMashKeys[8], sMashLeft[8];
static struct { int x0, y0, x1, y1, seen; } sReach[8];

static u16 mash(int i)
{
    int who = sTogether ? 0 : i;
    static u32 frame[8];
    if (i == who && (frame[who] != sFrame || !sFrame)) {
        frame[who] = sFrame;
        if (!sMashLeft[who]--) {
            static const u16 dirs[9] = { 0, 16, 32, 64, 128, 16 | 64, 16 | 128, 32 | 64, 32 | 128 };
            u32 r;
            sRand[who] = (sRand[who] ? sRand[who] : sMash * 2654435761u + who + 1) * 1103515245u + 12345;
            r = sRand[who] >> 8;
            sMashKeys[who] = dirs[r % 9] | ((r >> 4 & 7) == 0 ? 1 : 0) | ((r >> 7 & 7) == 0 ? 2 : 0) |
                             ((r >> 10 & 15) == 0 ? 256 : 0);
            sMashLeft[who] = 8 + (r >> 14) % 50;
        }
    }
    return sMashKeys[who];
}

static void reach(void)
{
    int i;
    for (i = 0; i < sPlayers; i++) {
        u32 link = R32(0x04001000 + i * 0x90 + 0x28);
        int x, y;
        if (!link)
            continue;
        x = (short)R16(link + 0x32), y = (short)R16(link + 0x36);
        if (!sReach[i].seen++)
            sReach[i].x0 = sReach[i].x1 = x, sReach[i].y0 = sReach[i].y1 = y;
        sReach[i].x0 = x < sReach[i].x0 ? x : sReach[i].x0, sReach[i].x1 = x > sReach[i].x1 ? x : sReach[i].x1;
        sReach[i].y0 = y < sReach[i].y0 ? y : sReach[i].y0, sReach[i].y1 = y > sReach[i].y1 ? y : sReach[i].y1;
    }
}

static void reach_report(void)
{
    int i;
    for (i = 0; i < sPlayers; i++)
        printf("  player %d: x %d..%d y %d..%d%s\n", i + 1, sReach[i].x0, sReach[i].x1, sReach[i].y0, sReach[i].y1,
               !sReach[i].seen ? " (no Link)" : sReach[i].x1 - sReach[i].x0 + sReach[i].y1 - sReach[i].y0 < 24 ? "  <- barely moved" : "");
}

static void lv_overlay(void);  // dsi_level.h
static void draw(int i)  // the running memory is player i's: its screen, its keys for the next frame
{
    struct Gba *own = &sGba[i];
    double t = now();
    render();
    sRenderTime += now() - t;
    lv_overlay();
#ifdef __SWITCH__
    nx_keep(i);
#endif
    if (wanted(sFrame + 1))
        sFrame++, shot(i), sFrame--;
    while (own->in < own->nIn && own->inFrame[own->in] <= sFrame + 1)
        own->held = own->inKeys[own->in++];
    if (sMash && sShared)
        own->held = mash(i);
    IO16(0x130) = 0x3FF & ~own->held;
}

static void run(void)  // main.c's loop
{
    for (;;) {
        int i;
        if (sShared) {  // the world's frame in player 1's coroutine, then a view pass for each other player
            G = &sGba[0];
            sNDrawn = 0, sDirty = 0;
            double t = now();
            co_run(0);
            sGameTime += now() - t;
            draw(0);
            if (!in_stage()) {
                sShared = 0;
                fprintf(stderr, "frame %u: shared: left the stage\n", sFrame);
            } else {
                gCpu = G->cpu;
                gCpu.r[13] -= 64;
                sInView = 1;
                for (i = 1; i < sPlayers; i++) {
                    t = now();
                    overlay_swap(i, 0);
                    view_pass();
                    sGameTime += now() - t;
                    draw(i);
                }
                overlay_swap(0, 0);
                play_late();
                sInView = 0;
                if (arrow_manager())
                    W8(arrow_manager() + 0x68, 0xFF);
            }
            link_exchange();
            if (sMash && sShared)
                reach();
        } else {
            for (i = 0; i < sGames; i++) {  // one game frame each, drawn; then the link
                G = &sGba[i];
                {
                    double t = now();
                    co_run(i);
                    sGameTime += now() - t;
                }
                draw(i);
            }
            link_exchange();
            if (sOneWorld)
                try_enter();
        }
#ifdef __SWITCH__
        nx_frame();
#endif
        if (++sFrame >= sFrames) {
            if (sWav) {  // the header, now the length is known
                u32 bytes = sWavSamples * 4;
                u32 h[11] = { 0x46464952, 36 + bytes, 0x45564157, 0x20746D66, 16, 0x00020001, 48000, 48000 * 4,
                              0x00100004, 0x61746164, bytes };
                rewind(sWav);
                fwrite(h, sizeof h, 1, sWav);
                fclose(sWav);
            }
            double all = now() - sStart;
            if (sMash)
                reach_report();
            printf("%u frames, %d players, in %.2f s: %.2f ms a frame (game %.2f, drawing %.2f)\n", sFrame, sPlayers, all,
                   all * 1000 / sFrame, (all - sRenderTime) * 1000 / sFrame, sRenderTime * 1000 / sFrame);
            exit(0);
        }
    }
}

// ---- BIOS calls (bios.c) ---------------------------------------------------------------------------------------------

static void lz77_or_rl(u32 src, u32 dst, int isRl, int vramMode)
{
    u32 n = R32(src) >> 8, o = 0;
    u8 *out = calloc(1, n + 256);
    src += 4;
    while (o < n) {
        u8 f = R8(src);
        src++;
        if (isRl) {
            u32 len = (f & 0x7F) + ((f & 0x80) ? 3 : 1);
            u8 v = 0;
            if (f & 0x80)
                v = R8(src), src++;
            while (len-- && o < n) {
                if (!(f & 0x80))
                    v = R8(src), src++;
                out[o++] = v;
            }
        } else {
            int b;
            for (b = 0; b < 8 && o < n; b++, f <<= 1) {
                if (f & 0x80) {
                    u32 len = (R8(src) >> 4) + 3, d = ((R8(src) & 15) << 8 | R8(src + 1)) + 1;
                    src += 2;
                    while (len-- && o < n)
                        out[o] = out[o - d], o++;
                } else
                    out[o++] = R8(src), src++;
            }
        }
    }
    for (o = 0; o < n; o += vramMode ? 2 : 1)
        if (vramMode)
            W16(dst + o, out[o] | out[o + 1] << 8);
        else
            W8(dst + o, out[o]);
    free(out);
}

static short fsine(u16 a)
{
    return (short)(__builtin_sinf(a * (6.2831853f / 65536.0f)) * 256.0f);
}

void gba_swi(u32 n, u32 *r0, u32 *r1, u32 *r2, u32 *r3)
{
    u32 i;
    switch (n) {
    case 0x01: return;
    case 0x04: case 0x05: frame(); return;
    case 0x06: {
        s32 a = *r0, b = *r1, q = b ? a / b : 0;
        *r0 = q, *r1 = b ? a % b : 0, *r3 = q < 0 ? -q : q;
        return;
    }
    case 0x08: {
        u32 x = *r0, r = 0;
        while ((u64)(r + 1) * (r + 1) <= x)
            r++;
        *r0 = r;
        return;
    }
    case 0x0B: case 0x0C: {
        u32 src = *r0, dst = *r1, c = *r2, cnt = c & 0x1FFFFF;
        int fill = c >> 24 & 1, word = n == 0x0C || (c >> 26 & 1), size = word ? 4 : 2;
        if (n == 0x0C)
            cnt = (cnt + 7) & ~7u;
        src &= ~(u32)(size - 1), dst &= ~(u32)(size - 1);
        for (i = 0; i < cnt; i++) {
            u32 s = src + (fill ? 0 : i * size);
            if (word)
                W32(dst + i * 4, R32(s));
            else
                W16(dst + i * 2, R16(s));
        }
        return;
    }
    case 0x0E: {  // BgAffineSet
        u32 src = *r0, dst = *r1, k = *r2;
        for (; k--; src += 20, dst += 16) {
            s32 tx = R32(src), ty = R32(src + 4);
            s32 dx = (s32)RS16(src + 8), dy = (s32)RS16(src + 10), sx = (s32)RS16(src + 12), sy = (s32)RS16(src + 14);
            u16 rot = R16(src + 16) & 0xFF00;
            int s = fsine(rot), c = fsine(rot + 0x4000);
            short pa = (c * sx) >> 8, pb = (-s * sx) >> 8, pc = (s * sy) >> 8, pd = (c * sy) >> 8;
            W16(dst, pa), W16(dst + 2, pb), W16(dst + 4, pc), W16(dst + 6, pd);
            W32(dst + 8, tx - (pa * dx + pb * dy));
            W32(dst + 12, ty - (pc * dx + pd * dy));
        }
        return;
    }
    case 0x0F: {  // ObjAffineSet
        u32 src = *r0, dst = *r1, k = *r2, stride = *r3;
        for (; k--; src += 6, dst += stride * 4) {
            s32 sx = (s32)RS16(src), sy = (s32)RS16(src + 2);
            u16 rot = R16(src + 4) & 0xFF00;
            int s = fsine(rot), c = fsine(rot + 0x4000);
            W16(dst, (c * sx) >> 8), W16(dst + stride, (-s * sx) >> 8);
            W16(dst + stride * 2, (s * sy) >> 8), W16(dst + stride * 3, (c * sy) >> 8);
        }
        return;
    }
    case 0x11: case 0x12: lz77_or_rl(*r0, *r1, 0, n == 0x12); return;
    case 0x14: case 0x15: lz77_or_rl(*r0, *r1, 1, n == 0x15); return;
    case 0x19: return;
    }
    die("swi %x", n);
}

// ---- main ------------------------------------------------------------------------------------------------------------


static void read_inputs(struct Gba *g, const char *file)
{
    FILE *f = fopen(file, "r");
    char buf[96], k[64], *c;
    if (!f)
        perror(file), exit(1);
    g->nIn = 0;
    while (fgets(buf, sizeof buf, f) && g->nIn < MAX_LINES) {
        u16 keys = 0;
        if (buf[0] == '#' || sscanf(buf, "%u %63s", &g->inFrame[g->nIn], k) != 2)
            continue;
        for (c = k; *c; c++)
            keys |= *c == 'A' ? 1 : *c == 'B' ? 2 : *c == 's' ? 4 : *c == 'S' ? 8 : *c == 'r' ? 16 : *c == 'l' ? 32 :
                    *c == 'U' ? 64 : *c == 'D' ? 128 : *c == 'R' ? 256 : *c == 'L' ? 512 : 0;
        g->inKeys[g->nIn++] = keys;
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    FILE *f;
    int i, p;
#ifdef __SWITCH__
    (void)argc, (void)argv, (void)f, (void)i;
    sFrames = 0xFFFFFFFFu;
    if (!nx_start())
        return 0;
#else
    if (argc < 3) {
        fprintf(stderr, "usage: boot ROM FRAMES [--players 2] [--inputs F] [--inputs1 F] [--lag F] [--shot N,N] [--out DIR]\n");
        return 2;
    }
    if (!(f = fopen(argv[1], "rb")) || !fread(rom, 1, sizeof rom, f))
        return perror(argv[1]), 1;
    fclose(f);
    sFrames = strtoul(argv[2], 0, 10);
    for (i = 3; i + 1 < argc; i += 2) {
        const char *o = argv[i], *v = argv[i + 1];
        if (!strcmp(o, "--shot"))
            sShots = v;
        else if (!strcmp(o, "--wav")) {
            if (!(sWav = fopen(v, "wb")) || fseek(sWav, 44, SEEK_SET))
                return perror(v), 1;
            sSound = 1;
        } else if (!strcmp(o, "--mash")) {
            sMash = strtoul(v, 0, 10);
        } else if (!strcmp(o, "--together")) {
            sTogether = atoi(v);
        } else if (!strcmp(o, "--dsi-level")) {  // STAGE:fsae.app
            const char *path = strchr(v, ':');
            if (!path || !lv_load(path + 1, atoi(v)))
                return fprintf(stderr, "no DSi stage from %s\n", v), 1;
        } else if (!strcmp(o, "--dsi-run")) {  // first STAGE:fsae.app
            const char *path = strchr(v, ':');
            if (!path || !lv_run(path + 1, atoi(v)))
                return fprintf(stderr, "no DSi run from %s\n", v), 1;
        } else if (!strcmp(o, "--dsi-map")) {  // fsae.app
            if (!lv_map(v))
                return fprintf(stderr, "no DSi map from %s\n", v), 1;
        } else if (!strcmp(o, "--dsi")) {
            if (!dsi_load(v))
                return fprintf(stderr, "no DSi sound data in %s\n", v), 1;
            sDsi = sHQ = 1;
        } else if (!strcmp(o, "--hq")) {
            sHQ = atoi(v);
        } else if (!strcmp(o, "--songs")) {
            char *e = (char *)v;
            for (sNSongs = 0; *e && sNSongs < 32; sNSongs++) {
                sSongs[sNSongs] = strtoul(e, &e, 10);
                e += *e == ',';
            }
        } else if (!strcmp(o, "--mute")) {
            sMute = strtoul(v, 0, 0);
        } else if (!strcmp(o, "--out"))
            sOut = v;
        else if (!strcmp(o, "--players"))
            sPlayers = atoi(v) < 1 ? 1 : atoi(v) > 8 ? 8 : atoi(v);
        else if (!strcmp(o, "--inputs"))
            read_inputs(&sGba[0], v), read_inputs(&sGba[1], v);
        else if (!strcmp(o, "--inputs0"))
            read_inputs(&sGba[0], v);
        else if (!strcmp(o, "--one-world"))
            sOneWorld = atoi(v);
        else if (!strncmp(o, "--inputs", 8) && o[8] >= '1' && o[8] <= '7' && !o[9])
            read_inputs(&sGba[o[8] - '0'], v);
        else if (!strcmp(o, "--lag") && (f = fopen(v, "r"))) {
            while (sNLag < MAX_LINES && fscanf(f, "%u %u", &sLagFrame[sNLag], &sLagCount[sNLag]) == 2)
                sNLag++;
            fclose(f);
        } else
            return fprintf(stderr, "bad option %s %s\n", o, v), 2;
    }
#endif
    set_handlers();
    sGames = sOneWorld ? 1 : sPlayers;
    {
        u32 r, o;
        for (r = 0; r < NOVERLAY; r++)
            for (o = sOverlay[r][0]; o < sOverlay[r][1]; o++)
                sPerPlayer[o / 8] |= 1 << (o % 8);
    }
    for (p = 0; p < sPlayers; p++) {
        G = &sGba[p];
        memset(eeprom, 0xFF, sizeof eeprom);
        IO16(0x130) = 0x3FF;
        GBAVideoSoftwareRendererCreate(&G->renderer);
        G->renderer.outputBuffer = G->pixels;
        G->renderer.outputBufferStride = 256;
        G->renderer.d.palette = (uint16_t *)pal;
        mgbaObjPalette = link_palette;
#pragma push_macro("vram")  // the renderer's own members of these names
#pragma push_macro("oam")
#undef vram
#undef oam
        G->renderer.d.vram = (uint16_t *)G->G_vram;
        G->renderer.d.oam = (union GBAOAM *)G->G_oam;
#pragma pop_macro("vram")
#pragma pop_macro("oam")
        G->renderer.d.cache = NULL;
        G->renderer.d.init(&G->renderer.d);
        G->cpu.r[13] = 0x03007F00;  // crt0's user stack
        co_create(p);
    }
#ifdef __SWITCH__
    saves(1);
#endif
    sStart = now();
    run();
    return 0;
}
