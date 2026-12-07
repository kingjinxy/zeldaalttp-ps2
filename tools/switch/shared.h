// The shared world (src/ps2/shared.c, built there with SHARED_WORLD=1 ONE_WORLD=1) against boot.c's memory; included by
// boot.c. Player 1's game runs the world in sGba[0]; every other player is that world plus an overlay of its own bytes
// (src/ps2/overlay_ranges.h), kept in its sGba[i] at the same places and swapped in for a view pass each frame.
#include "../../src/ps2/overlay_ranges.h"

#define NOVERLAY (sizeof(sOverlay) / sizeof(sOverlay[0]))
#define LIVE_SIZE 0x78000u

static int sInView, sAsPlayer = -1, sSplit;  // sSplit: a stage has been shared; outside one (credits, lobby) the others' keys still go in
static u8 sPerPlayer[LIVE_SIZE / 8];
static struct Gba sPark;  // player 1's own bytes while another's are in the live block (sGba[0] is the live block)
#define OWN(i) ((i) ? &sGba[i] : &sPark)

// a live-block offset (tlb.c's layout) in player g's memory
static u8 *at(struct Gba *g, u32 off)
{
    if (off < 0x40000)
        return g->G_ewram + off;
    if (off < 0x48000)
        return g->G_iwram + off - 0x40000;
    if (off < 0x49000)
        return g->G_io + off - 0x48000;
    if (off < 0x4A000)
        return g->moved + off - 0x49000;
    if (off < 0x50000)
        return g->G_pal + off - 0x4A000;
    if (off < 0x70000)
        return g->G_vram + off - 0x50000;
    return g->G_oam + off - 0x70000;
}

// where player sPeek's byte at GBA address a is while the world is shared (ps2_shared_ptr)
static u8 *peek(u32 a)
{
    u32 off;
    switch (a >> 24) {
    case 2: off = a & 0x3FFFF; break;
    case 3: off = 0x40000 + (a & 0x7FFF); break;
    case 4: off = (a & 0xFFFFFF) < 0x1000 ? 0x48000 + (a & 0x3FF) : 0x49000 + (a & 0xFFF); break;
    default: return 0;
    }
    return at(sPeek != sHolder && (sPerPlayer[off / 8] >> (off % 8) & 1) ? OWN(sPeek) : &sGba[0], off);
}

static void overlay_swap(int inst, int keepStack)
{
    u32 r;
    if (inst == sHolder)
        return;
    for (r = 0; r < NOVERLAY; r++) {
        u32 a = sOverlay[r][0], n = sOverlay[r][1] - a;
        if (keepStack && a >= 0x47B00 && a < 0x48000)
            continue;
        memcpy(at(OWN(sHolder), a), at(&sGba[0], a), n);
        memcpy(at(&sGba[0], a), at(OWN(inst), a), n);
    }
    sHolder = inst;
}

void gs_hook_ps2_as_player(u32 e)  // AS_PLAYER: do what follows with player r0's own bytes in place
{
    int p = gCpu.r[0];
    (void)e;
    if (!sShared)
        gCpu.r[0] = R8(0x03000414) == p;
    else if (p == sHolder)
        gCpu.r[0] = 1;
    else if (p < 0 || p >= sPlayers)
        gCpu.r[0] = 0;
    else {
        sAsPlayer = sHolder;
        overlay_swap(p, 1);
        gCpu.r[0] = 1;
    }
    gCpu.r[15] = gCpu.r[14];
}

void gs_hook_ps2_as_player_end(u32 e)
{
    (void)e;
    if (sAsPlayer >= 0)
        overlay_swap(sAsPlayer, 1);
    sAsPlayer = -1;
    gCpu.r[15] = gCpu.r[14];
}

// PORT_KEYS (include/variables.h): every player's buttons of this frame into the game's tables of keys held and newly
// pressed (moved to 0x04001580 and 0x04001590, room for 8). Bit 0x400, which the link adds to the keys, is kept as the
// game had it (players 5-8, whom the link doesn't carry: from their gUnknown_02000010). The tables are the world's: a view pass, which runs the game's update again, gets the world frame's.
void gs_hook_ps2_port_keys(u32 e)
{
    static u16 held[8], pressed[8];
    int i;
    (void)e;
    if (sShared || sSplit)
        for (i = 0; i < sPlayers; i++) {
            if (!sInView) {
                u16 v = (sGba[i].held & 0x3FF) | (i < 4 ? R16(0x04001580 + 2 * i) & 0x400 :
                        *at(i != sHolder && (sPerPlayer[2] & 1) ? OWN(i) : &sGba[0], 0x10) & 0x7F ? 0x400 : 0);
                pressed[i] = R32(0x03000494) > 7 ? v & ~held[i] : 0;
                held[i] = v;
            }
            W16(0x04001580 + 2 * i, held[i]);
            W16(0x04001590 + 2 * i, pressed[i]);
        }
    gCpu.r[15] = gCpu.r[14];
}

// ---- the view pass ----

static u32 sDrawn[512];
static int sNDrawn;

// The game queues an entity's sound effects (count 0x0201EF20, ids 0x0201EDD0) and plays them from that entity's draw step if
// it's on the screen (sub_08003704). One world draws only for player 1's camera, so a sound out of player 1's view is
// kept here with its entity and played (play_late) when a view has the entity on its screen. heard: 0 not yet, 2 due, 1 played.
static struct { u32 e; u8 n, heard; u16 id[8]; } sSnd[64];
static int sNSnd;

static u32 visible(u32 e)  // sub_08003704: the entity is on the screen of the camera in place
{
    struct Cpu save = gCpu;
    u32 r;
    gCpu.r[0] = e, gCpu.r[14] = MAGIC | 1, gCpu.r[15] = F_sub_08003704;
    do
        gstate_run(gCpu.r[15]);
    while ((gCpu.r[15] | 1) != (MAGIC | 1));
    r = gCpu.r[1];
    gCpu = save;
    return r;
}

void gba_seen(u32 r0)  // rt.h's GSTATE_TRACE: an entity's draw step (sub_08003688)
{
    if (sShared && sHolder == 0 && !sInView && sNDrawn < 512) {
        u32 n = R8(0x0201EF20), i;
        if (n > 8)
            n = 8;
        if (!sNDrawn)
            sNSnd = 0;
        if (n && sNSnd < 64) {
            sSnd[sNSnd].e = r0, sSnd[sNSnd].n = n, sSnd[sNSnd].heard = visible(r0) != 0;
            for (i = 0; i < n; i++)
                sSnd[sNSnd].id[i] = R16(0x0201EDD0 + 2 * i);
            sNSnd++;
        }
        sDrawn[sNDrawn++] = r0;
    }
}

static void queue_sounds(u32 e)  // a view has e on its screen: its sounds that no view has heard are due
{
    int i;
    for (i = 0; i < sNSnd; i++)
        if (sSnd[i].e == e && !sSnd[i].heard && visible(e))
            sSnd[i].heard = 2;
}

// after the views, with player 1's bytes back in place (the sound engine's track state is per player: played during a
// view pass the sound would be lost with the swap): play the due sounds as the draw step does
static void play_late(void)
{
    int i, k;
    for (i = 0; i < sNSnd; i++)
        if (sSnd[i].heard == 2) {
            for (k = 0; k < sSnd[i].n; k++)
                call(F_sub_0800D1C0, sSnd[i].e, sSnd[i].id[k]);
            sSnd[i].heard = 1;
        }
}

static u32 arrow_manager(void)
{
    u32 list, e;
    for (list = 0x03005960; list < 0x030059A0; list += 8)
        for (e = R32(list + 4); e != list; e = R32(e + 4))
            if (R8(e + 8) == 6 && R8(e + 9) == 16 && R8(e + 0x0A) == 0)
                return e;
    return 0;
}

static struct { u32 e, x, y, z; u8 col; } sMarker;

static void draw_entities(void)
{
    u32 own = R32(R32(0x03006730) + 0x28), m = arrow_manager();
    int k;
    if (m) {
        W8(m + 0x68 + R8(0x03000414), 0xFF);
        call(F_DoObjectEntity, m, 0);
    }
    for (k = 0; k < sNDrawn; k++) {
        u32 e = sDrawn[k];
        if (e == m)
            continue;
        queue_sounds(e);
        if (R8(e + 8) == 6 && R8(e + 9) == 16)
            call(F_DoObjectEntity, e, 0);
        else if (R8(e + 8) == 6 && R8(e + 9) == 46 && R8(e + 0x0A) == 0) {  // the YOU marker, over the viewer's Link
            u32 link = R32(e + 0x4C);
            sMarker.e = e, sMarker.x = R32(e + 0x30), sMarker.y = R32(e + 0x34), sMarker.z = R32(e + 0x38);
            sMarker.col = R8(e + 0x1E);
            W16(e + 0x32, R16(own + 0x32));
            W16(e + 0x36, R16(own + 0x36));
            W16(e + 0x3A, R16(e + 0x3A) + R16(own + 0x3A) - R16(link + 0x3A));
            W8(e + 0x1E, (sMarker.col & 0xF0) | ((R8(own + 0x0A) + 7) & 15));
            call(F_sub_08003688, e, 0);
        } else
            call(F_sub_08003688, e, 0);
    }
}

// A tile change (a bush cut, a chest opened, a door or switch) marks the screen's BG map for rebuilding (gUnknown_02000028,
// one flag per buffer), in the memory of the player whose pass ran it: player 1's. The others' flags are their own, so their
// maps stayed as they were until their camera scrolled. The world pass's rebuild (sub_08008ED8, which clears nothing itself
// but the frame's VBlank does) is watched for its flag; each view pass then sets its own.
static int sDirty;

void gba_map_build(void)  // rt.h's GSTATE_TRACE: sub_08008ED8 starts
{
    if (sShared && sHolder == 0 && !sInView && R8(0x02000028 + (R8(0x03000204) & 1)))
        sDirty = 1;
}

static void view_pass(void)
{
    u32 pause;
    call(F_rom2_read_keys, 0, 0);
    W32(0x03000BF0, call(F_sub_0800C54C, 0x040015D8, 0));
    call(F_sub_08036864, 0, 0);
    if (call(F_sub_08037554, 0, 0)) {
        pause = R8(0x03000E31) || (u8)call(F_sub_0803781C, 8, 0) || R8(0x0201EF18);
        if (pause) {
            call(F_sub_0802D988, 0, 0);
            call(F_sub_0802CD3C, 0, 0);
        } else {
            u8 rot;
            draw_entities();
            call(F_sub_08015D9C, 0, 0);
            if (sDirty)
                W8(0x02000028 + (R8(0x03000204) & 1), 1);
            call(F_sub_08008ED8, 0, 0);
            call(F_sub_0802CD3C, 0, 0);
            rot = R8(0x03006C80 + 0x6C);
            call(F_sub_08052A88, 0, 0);
            W8(0x03006C80 + 0x6C, rot);
            call(F_sub_08000BAC, 0, 0);
            if (sMarker.e) {
                W32(sMarker.e + 0x30, sMarker.x), W32(sMarker.e + 0x34, sMarker.y), W32(sMarker.e + 0x38, sMarker.z);
                W8(sMarker.e + 0x1E, sMarker.col);
                sMarker.e = 0;
            }
        }
        call(F_sub_08037574, 0, 0);
    }
    call(F_sub_080368A0, 0, 0);
    call(F_sub_0800D788, 0, 0);
    call(F_sub_0802C940, 0, 0);
    call(F_sub_0800B524, 0, 0);
    vblank();
}

#define START_BYTE(a) R8(a)
#include "../../src/ps2/start_tile.h"

// ---- entering and leaving ----

static int in_stage(void) { return sGba[0].G_iwram[0x46D10 - 0x40000] == 2 && sGba[0].G_iwram[0x45050 - 0x40000] == 9; }

static void try_enter(void)
{
    int i, n;
    u32 r, m;
    G = &sGba[0];
    if (!in_stage())
        return;
    gCpu = G->cpu;
    gCpu.r[13] -= 64;  // below the suspended game's frames
    for (i = 0; i < 0x8C; i++)  // players 5-8's per-player fields of gUnknown_03006C80, as players 1-4's
        W8(0x04001680 + i, R8(0x03006C80 + i));
    for (i = 0; i < 16; i++)
        W8(0x04001680 + 0x70 + i, 0);
    for (i = 0; i < 4 * 0x70; i++)
        W8(0x04001710 + i, 0);
    unsigned short taken[8];  // the tiles Links stand on
    int ntaken = 0, tx, ty;
    for (i = 0; i < 4; i++) {
        u32 l = R32(0x04001000 + i * 0x90 + 0x28);
        if (l)  // Entity x, y pixels at +0x32, +0x36
            taken[ntaken++] = (R16(l + 0x36) >> 4 & 63) * 64 + (R16(l + 0x32) >> 4 & 63);
    }
    for (i = 4; i < sPlayers; i++) {  // their records and Links, on a free tile by player (n - 4)'s (start_tile.h)
        u32 rec = 0x04001000 + i * 0x90, src = rec - 4 * 0x90, l = R32(src + 0x28);
        if (!l)
            continue;
        for (n = 0; n < 0x90; n++)
            W8(rec + n, R8(src + n));
        W32(rec + 0x2C, 0);
        start_tile(R16(l + 0x32) >> 4 & 63, R16(l + 0x36) >> 4 & 63, taken, ntaken, &tx, &ty);
        taken[ntaken++] = ty * 64 + tx;
        call3(F_sub_08012824, i, tx, ty);
    }
    for (i = 1; i < sPlayers; i++) {
        struct Gba *g = &sGba[i];
        u16 *own;
        for (r = 0; r < NOVERLAY; r++)
            memcpy(at(g, sOverlay[r][0]), at(&sGba[0], sOverlay[r][0]), sOverlay[r][1] - sOverlay[r][0]);
        *at(g, 0x40414) = i;
        *(u32 *)at(g, 0x46730) = 0x04001000 + i * 0x90;
        *(u32 *)at(g, 0x40450) = R32(0x04001000 + i * 0x90 + 0x28);
        *at(g, 0x30790) = 0;
        sPeek = i, sHolder = 0, sShared = 1;
        own = (u16 *)peek(0x04001480 + 32 * i);
        sPeek = -1, sShared = 0;
        for (r = 0; r < 16; r++)
            if (own[r] == 0xC000)
                own[r] = 0;
    }
    if ((m = arrow_manager())) {  // the arrow for player 1's Link
        u32 a = call3(F_CreateObject, 16, 1, 0);
        if (a) {
            W32(a + 0x54, m);
            W32(a + 0x58, R32(0x04001000 + 0x28));
            W8(a + 0x18, sPlayers - 1);
        }
    }
    sHolder = 0, sNDrawn = 0, sShared = 1, sSplit = 1;
    fprintf(stderr, "frame %u: shared: the world runs once from here (%d players)\n", sFrame, sPlayers);
}
