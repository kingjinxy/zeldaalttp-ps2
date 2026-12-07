// Runtime for tools/switch/rom2c.py's C (the Switch experiment): include/gstate.h's model with the CPU state in host
// memory and every access through rt.c's GBA memory model, so it runs on a 64-bit host.
#ifndef SWITCH_RT_H
#define SWITCH_RT_H
#include "auto.h"  // types and the register-shift macros; its memory macros are replaced below
#undef R8
#undef R16
#undef R32
#undef RS8
#undef RS16
#undef W8
#undef W16
#undef W32

void *tr_ptr(u32 a, int write);  // tools/tr_check.c
void tr_write(u32 a, u32 v, int size);
#define R8(a) (*(u8 *)tr_ptr((a), 0))
// unaligned loads as on the ARM7TDMI (include/gba_tr.h's LDR32 and friends)
static inline u32 R16(u32 a) { u32 h = *(u16 *)tr_ptr(a & ~1u, 0); return (a & 1) ? (h >> 8) | (h << 24) : h; }
static inline u32 R32(u32 a) { u32 w = *(u32 *)tr_ptr(a & ~3u, 0), s = (a & 3) * 8; return s ? (w >> s) | (w << (32 - s)) : w; }
#define RS8(a) ((u32)(s32)(s8)R8(a))
static inline u32 RS16(u32 a) { return (a & 1) ? RS8(a) : (u32)(s32)(short)R16(a); }
#define W8(a, x) tr_write((a), (u8)(x), 1)
#define W16(a, x) tr_write((a), (u16)(x), 2)
#define W32(a, x) tr_write((a), (u32)(x), 4)

struct Cpu { u32 r[16], n, z, c, v; };
extern struct Cpu gCpu;
struct Entry { u32 addr; void (*fn)(u32); u32 off; };
void gstate_run(u32 a);  // run the code at GBA address a as a jump
void gstate_bad(u32 a);
void gba_swi(u32 n, u32 *r0, u32 *r1, u32 *r2, u32 *r3);  // tools/tr_check.c
u32 gba_untranslated(const char *name);

void gba_seen(u32 r0);  // the shared world watches entity draw steps (boot.c; src/ps2/shared.c)
void gba_map_build(void);  // and the BG map rebuild (sub_08008ED8)
#define GSTATE_TRACE(a) do { if ((u32)(uintptr_t)(a) == 0x08003688u) gba_seen(r0); else if ((u32)(uintptr_t)(a) == 0x08008ED8u) gba_map_build(); } while (0)
#define GSTATE_LOCALS u32 r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, lr, n, z, c, v
#define GSTATE_LOAD() (r0 = gCpu.r[0], r1 = gCpu.r[1], r2 = gCpu.r[2], r3 = gCpu.r[3], r4 = gCpu.r[4], \
    r5 = gCpu.r[5], r6 = gCpu.r[6], r7 = gCpu.r[7], r8 = gCpu.r[8], r9 = gCpu.r[9], r10 = gCpu.r[10], \
    r11 = gCpu.r[11], r12 = gCpu.r[12], lr = gCpu.r[14], n = gCpu.n, z = gCpu.z, c = gCpu.c, v = gCpu.v)
#define GSTATE_STORE() (gCpu.r[0] = r0, gCpu.r[1] = r1, gCpu.r[2] = r2, gCpu.r[3] = r3, gCpu.r[4] = r4, \
    gCpu.r[5] = r5, gCpu.r[6] = r6, gCpu.r[7] = r7, gCpu.r[8] = r8, gCpu.r[9] = r9, gCpu.r[10] = r10, \
    gCpu.r[11] = r11, gCpu.r[12] = r12, gCpu.r[14] = lr, gCpu.n = n, gCpu.z = z, gCpu.c = c, gCpu.v = v)
#define GSTATE_JUMP_IN(base, size, t) do { u32 tt_ = (t) & ~1u; \
    if (tt_ - (u32)(uintptr_t)(base) < (size)) { e = tt_ - (u32)(uintptr_t)(base); goto dispatch; } \
    GSTATE_STORE(); gCpu.r[15] = (t); return; } while (0)
#define GSTATE_RETURNED_IN(base, size, ret) do { if ((gCpu.r[15] ^ (u32)(uintptr_t)(ret)) & ~1u) { u32 tt_ = gCpu.r[15] & ~1u; \
    if (tt_ - (u32)(uintptr_t)(base) < (size)) { e = tt_ - (u32)(uintptr_t)(base); goto dispatch; } return; } } while (0)
typedef __UINTPTR_TYPE__ uintptr_t;
#endif
