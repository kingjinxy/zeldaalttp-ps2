// PS2: the shared world (make SHARED_WORLD=1; docs/Planning Doc.md Phase 5, step 5c). While every instance is in a
// stage, the world runs once, in instance 0, and the other players keep only their per-player bytes: an overlay of
// the ranges in overlay_ranges.h (what differed between linked GBAs in session 1's stage, tools/ps2/overlay_ranges.py)
// kept in their saved blocks (tlb.c, 0x01900000 + i MB). Each frame instance 0's thread runs its whole frame (the world
// and player 0's view); then for each other player its overlay is swapped into the live block and the view pass runs
// on the main thread: that player's keys and link packet, camera, the off-screen arrows, HUD, sprite list, text and the
// VBlank copies, the code the step 5b measurements found writing per-player state (walkthrough steps 43-46).
// Outside a stage (file select, lobby, the link setup, results) the players differ for real, so the instances run
// separately as before; leaving the stage rebuilds each saved block as the world plus that player's overlay.
// shortcut: the overlay comes from one recorded stage; scenes it doesn't cover may need more ranges (SHARED_CHECK logs
// world bytes a view pass changes).
#ifdef SHARED_WORLD
#include <kernel.h>
#include <string.h>
#include "overlay_ranges.h"

#define NOVERLAY (sizeof(sOverlay) / sizeof(sOverlay[0]))
#define SAVED(i) ((u8 *)(0x01900000u + (u32)(i) * 0x80000u))  // as tlb.c
#define LIVE_SIZE 0x78000u

void ps2_log(const char *fmt, ...);
void ps2_vblank_run(void);
void ps2_input_frame(int inst);
extern int ps2_cur_instance;
extern u32 ps2_gstate_watch;
extern u8 gUnknown_0200B1D0[];  // the key ring [player][16] (moved to 0x04001480)
extern u8 gUnknown_03006A30[];  // the player records, 0x90 each (moved to 0x04001000 in the PS2 build)

int ps2_shared;           // 1 while the world runs once
static int sInstances;    // players
static int sHolder;       // whose per-player bytes are in the live block
static u8 sPerPlayer[LIVE_SIZE / 8];  // bit per live-block byte: in the overlay

// a live-block offset as the GBA address it's mapped at (tlb.c's layout)
static void *live(u32 off)
{
    if (off < 0x40000)
        return (void *)(0x02000000u + off);
    if (off < 0x48000)
        return (void *)(0x03000000u + off - 0x40000);
    if (off < 0x4A000)
        return (void *)(0x04000000u + off - 0x48000);
    if (off < 0x50000)
        return (void *)(0x05000000u + off - 0x4A000);
    if (off < 0x70000)
        return (void *)(0x06000000u + off - 0x50000);
    return (void *)(0x07000000u + off - 0x70000);
}

void ps2_shared_init(void)
{
    u32 r, o;
    for (r = 0; r < NOVERLAY; r++)
        for (o = sOverlay[r][0]; o < sOverlay[r][1]; o++)
            sPerPlayer[o / 8] |= 1 << (o % 8);
}

int ps2_shared_holder(void) { return sHolder; }

// where instance inst's byte at live-block offset off is while the world is shared (tlb.c's ps2_inst_ptr)
void *ps2_shared_ptr(int inst, u32 off)
{
    if (inst != sHolder && (sPerPlayer[off / 8] >> (off % 8) & 1))
        return SAVED(inst) + off;
    return live(off);
}

// n bytes (a multiple of 4) between two places with the same alignment mod 16, as the live and saved blocks have: 16
// bytes at a time (the swaps of a frame move 670 KB)
static void copy(void *dst, const void *src, u32 n)
{
    u32 *d = dst;
    const u32 *s = src;
    for (; n && ((u32)d & 15); n -= 4)
        *d++ = *s++;
    for (; n >= 16; n -= 16, d += 4, s += 4)
        __asm__ volatile("lq $8, 0(%1)\n sq $8, 0(%0)" : : "r"(d), "r"(s) : "$8", "memory");
    for (; n; n -= 4)
        *d++ = *s++;
}

// put player inst's per-player bytes in the live block (the holder's go back to its saved block). keep_stack: not the
// IWRAM stack top (0x03007B00-0x03007FFF), for a switch in the middle of a frame (AS_PLAYER), whose code runs on it
static void overlay_swap_k(int inst, int keep_stack)
{
    u32 r;
    if (inst == sHolder)
        return;
    for (r = 0; r < NOVERLAY; r++) {
        u32 a = sOverlay[r][0], n = sOverlay[r][1] - a;
        if (keep_stack && a >= 0x47B00 && a < 0x48000)
            continue;
        copy(SAVED(sHolder) + a, live(a), n);
        copy(live(a), SAVED(inst) + a, n);
    }
    sHolder = ps2_cur_instance = inst;
}

static void overlay_swap(int inst) { overlay_swap_k(inst, 0); }

// AS_PLAYER (include/variables.h): game code doing something for one player only ("is it me?") runs as that player:
// with the world shared, that player's own bytes are put in place for it, and the holder's back after
static int sAsPlayer = -1;  // whose bytes AS_PLAYER put in place (-1: none switched)

int ps2_as_player(int p)
{
    if (!ps2_shared)
        return *(volatile u8 *)0x03000414 == p;
    if (p == sHolder)
        return 1;
    if (p < 0 || p >= sInstances)
        return 0;
    sAsPlayer = sHolder;
    overlay_swap_k(p, 1);
    return 1;
}

void ps2_as_player_end(void)
{
    if (sAsPlayer >= 0)
        overlay_swap_k(sAsPlayer, 1);
    sAsPlayer = -1;
}

// PORT_KEYS (include/variables.h): every player's buttons of this frame into the game's tables of keys held and newly
// pressed (gUnknown_03000940, gUnknown_03005E10; moved, room for 8), from each player's KEYINPUT. Bit 0x400 (a menu is
// open), which the link adds, is kept; the link doesn't carry players 5-8, so theirs comes from gUnknown_02000010. The tables are the world's: a view pass, which runs the game's update again, gets the world frame's.
extern u16 gUnknown_03000940[], gUnknown_03005E10[];
static int sInView;
void ps2_port_keys(void)
{
    static u16 held[8], pressed[8];
    int i;
    if (!ps2_shared)
        return;
    for (i = 0; i < sInstances; i++) {
        if (!sInView) {
            u16 v = (~*(volatile u16 *)ps2_shared_ptr(i, 0x48130) & 0x3FF) | (i < 4 ? gUnknown_03000940[i] & 0x400 :
                    *(volatile u8 *)ps2_shared_ptr(i, 0x10) & 0x7F ? 0x400 : 0);  // 5-8: the menu-open flag, own byte
            pressed[i] = *(volatile u32 *)0x03000494 > 7 ? v & ~held[i] : 0;
            held[i] = v;
        }
        gUnknown_03000940[i] = held[i];
        gUnknown_03005E10[i] = pressed[i];
    }
}

// ---- the view pass ----------------------------------------------------------------------------------------------------

void rom2_read_keys(void);
u32 sub_0800C54C(u8 *);
void sub_08036864(void), sub_080368A0(void), sub_0800D788(void), sub_0802C940(void), sub_0800B524(void);
void sub_08015D9C(void), sub_08008ED8(void), sub_0802CD3C(void), sub_08000BAC(void), sub_08037574(void), sub_0802D988(void);
int sub_08037554(void);
unsigned char sub_0803781C(unsigned short);
void DoObjectEntity(void *);
void sub_08052A88(void);
extern u8 gUnknown_03006C80x __asm__("gUnknown_03006C80");
void *CreateObject(u32, u32, u32);
void sub_08012824(u8 n, u8 tx, u8 ty);  // creates player n's Link at tile (tx, ty) (file_select.c)
extern u32 gUnknown_03000BF0;
extern u8 gUnknown_03000FF8[];
#define E20_UNK11 (*(volatile u8 *)0x03000E31)  // gUnknown_03000E20.unk11: the stage is paused (world)
#define PAUSE_UI (*(volatile u8 *)0x0201EF18)   // this player's pause screen state (sub_0802D988's table index)

void sub_08003688(void *);
extern u8 sub_08003688__base[];

// the entities whose draw step ran in instance 0's frame, in order (ps2_gstate_seen: the gstate entry watch on
// sub_08003688). An entity draws only in some states (its handler decides), so the view pass replays this list rather
// than every entity in the lists.
static u32 sDrawn[512];
static int sNDrawn;

void ps2_gstate_seen(u32 r0)
{
    if (sHolder == 0 && ps2_cur_instance == 0 && sNDrawn < 512)  // instance 0's frame, not a view pass
        sDrawn[sNDrawn++] = r0;
}

// the draw steps of instance 0's frame again, for this player's screen: sub_08003688 puts a visible entity that's on
// this player's screen into the draw lists sub_08000BAC turns into sprites (instance 0's frame emptied them). The
// off-screen arrows (object 16, sub_08052B88) run their whole update instead, positioned from this player's camera; it
// ends in the same draw step. The sound queue sub_08003688 plays from is empty after instance 0's frame.
// shortcut: an arrow instance 0's frame didn't update isn't drawn; fine while every player has one (all Links in play).
// The YOU marker (object 46 form 0, sub_0805792C) is created by the local GBA alone, over its own Link in that Link's
// colours (palette form + 7). Each viewer gets it over its own Link: drawn with the viewer's Link's position (the same
// bob offset) and palette, then put back (kind 2 of step 5b, worked out at draw time).
// the other players' off-screen arrows (object 16; kind 1 of step 5b): the manager (form 0, sub_08052CE4) works out
// each other player's direction from the viewer's camera into its bytes 0x68 + player; an arrow (form 1) per player
// (its parameter) draws from that. Its own slot isn't written for the viewer, so it's set to "none" (0xFF) for each
// viewer before drawing.
static u8 *arrow_manager(void)
{
    u8 *list, *e;
    for (list = (u8 *)0x03005960; list < (u8 *)0x030059A0; list += 8)
        for (e = *(u8 **)(list + 4); e != list; e = *(u8 **)(e + 4))
            if (e[8] == 6 && e[9] == 16 && e[0x0A] == 0)
                return e;
    return 0;
}

static struct { u8 *e; u32 x, y, z; u8 pal; } sMarker;  // put back after the sprite list (sub_08000BAC reads them)

static void draw_marker(u8 *e, u8 *own)
{
    u8 *link = *(u8 **)(e + 0x4C);
    sMarker.e = e, sMarker.x = *(u32 *)(e + 0x30), sMarker.y = *(u32 *)(e + 0x34), sMarker.z = *(u32 *)(e + 0x38);
    sMarker.pal = e[0x1E];
    *(s16 *)(e + 0x32) = *(s16 *)(own + 0x32);
    *(s16 *)(e + 0x36) = *(s16 *)(own + 0x36);
    *(s16 *)(e + 0x3A) += *(s16 *)(own + 0x3A) - *(s16 *)(link + 0x3A);
    e[0x1E] = (sMarker.pal & 0xF0) | ((own[0x0A] + 7) & 15);
    sub_08003688(e);
}

static void marker_back(void)
{
    u8 *e = sMarker.e;
    if (!e)
        return;
    *(u32 *)(e + 0x30) = sMarker.x, *(u32 *)(e + 0x34) = sMarker.y, *(u32 *)(e + 0x38) = sMarker.z;
    e[0x1E] = sMarker.pal;
    sMarker.e = 0;
}

static void draw_entities(void)
{
    u8 *own = *(u8 **)(*(u8 **)0x03006730 + 0x28);  // this player's Link (gUnknown_03006730->unk28)
    u8 *m = arrow_manager();
    int k;
    if (m) {  // the manager first: an arrow made later (ps2_shared_try_enter) can sit before it in the lists
        m[0x68 + *(volatile u8 *)0x03000414] = 0xFF;
        DoObjectEntity(m);
    }
    for (k = 0; k < sNDrawn; k++) {
        u8 *e = (u8 *)sDrawn[k];
        if (e == m)
            continue;
        if (e[8] == 6 && e[9] == 16)
            DoObjectEntity(e);
        else if (e[8] == 6 && e[9] == 46 && e[0x0A] == 0)
            draw_marker(e, own);
        else
            sub_08003688(e);
    }
}

// the per-player part of a stage frame (main.c's loop around sub_08038A30, the stage's frame function), for the
// player whose overlay is live
static void view_pass(void)
{
    u32 cpu[20];  // gCpu (include/gstate.h): the main thread's game calls use it too
    memcpy(cpu, (void *)0x0203C000, sizeof(cpu));
    rom2_read_keys();
    gUnknown_03000BF0 = sub_0800C54C(gUnknown_03000FF8);
    sub_08036864();
    if (sub_08037554()) {
        // the pause path also while this player's pause screen is still up: the unpause clears the world's flag in
        // instance 0's frame, before this player's own last pause step (state 3 back to 0) has run
        if (E20_UNK11 || sub_0803781C(8) || PAUSE_UI) {
            sub_0802D988();
            sub_0802CD3C();
        } else {
            draw_entities();  // before the camera moves, as in the stage frame (UpdateAllEntities comes first)
            sub_08015D9C();  // camera
            sub_08008ED8();  // BG streaming: this camera's edges into this player's BG maps
            sub_0802CD3C();  // HUD
            {  // the arrows queued by their updates (gUnknown_03006C80.unk70); its rotation counter (unk6C) is the
               // world's, stepped once a frame by instance 0
                u8 *c80 = (u8 *)&gUnknown_03006C80x, rot = c80[0x6C];
                sub_08052A88();
                c80[0x6C] = rot;
            }
            sub_08000BAC();  // sprite list
            marker_back();
        }
        sub_08037574();
    }
    sub_080368A0();  // this player's link packet
    sub_0800D788();  // text
    sub_0802C940();
    sub_0800B524();  // the frame flip
    ps2_vblank_run();
    memcpy((void *)0x0203C000, cpu, sizeof(cpu));
}

#ifdef SHARED_CHECK  // the world bytes a view pass changes (it should change none), copied around it in block 8
static void check_before(void) { memcpy(SAVED(8), live(0), 0x40000); memcpy(SAVED(8) + 0x40000, live(0x40000), 0x8000); }
static void check_after(int inst)
{
    static u32 seen[64][2];
    static int nseen;
    u32 o, a = 0, n = 0;
    for (o = 0; o <= 0x48000; o++) {
        int ch = o < 0x48000 && !(o >= 0x3C000 && o < 0x40000) && !(sPerPlayer[o / 8] >> (o % 8) & 1) &&
                 SAVED(8)[o] != *(u8 *)live(o);
        if (ch && !n++)
            a = o;
        if (!ch && n && (o - a > n + 8 || o == 0x48000)) {  // a run (gaps up to 8) ended: log it once
            int k;
            for (k = 0; k < nseen && !(a >= seen[k][0] && a < seen[k][1]); k++)
                ;
            if (k == nseen && nseen < 64) {
                seen[nseen][0] = a, seen[nseen][1] = o, nseen++;
                ps2_log("shared: view pass %d changed world bytes %08x-%08x", inst, (u32)live(a), (u32)live(o - 1) + 1);
            }
            n = 0;
        }
    }
}
#else
#define check_before() ((void)0)
#define check_after(i) ((void)0)
#endif

// the other players' frames: each one's view pass and screen, with its overlay live; player 0's back at the end
void ps2_shared_views(int instances, void (*render)(int inst))
{
    int i;
    sInView = 1;
    for (i = 1; i < instances; i++) {
        overlay_swap(i);
        check_before();
        view_pass();
        check_after(i);
        render(i);
        ps2_input_frame(i);  // keys for this player's next frame
    }
    overlay_swap(0);
    sInView = 0;
    sNDrawn = 0;  // for instance 0's next frame
    {
        u8 *m = arrow_manager();
        if (m)
            m[0x68] = 0xFF;  // player 1's own slot, which the other views wrote
    }
}

#define START_BYTE(a) (*(volatile u8 *)(a))
#include "start_tile.h"

// ---- entering and leaving ----------------------------------------------------------------------------------------------

#define MAIN_STATE 0x46D10u  // live-block offsets: gMainState (2: Four Swords), gUnknown_03005050 (9: the stage loop)
#define STAGE_STATE 0x45050u

static int in_stage(int inst)
{
    u8 *m = inst == ps2_cur_instance ? (u8 *)live(MAIN_STATE) : SAVED(inst) + MAIN_STATE;
    u8 *s = inst == ps2_cur_instance ? (u8 *)live(STAGE_STATE) : SAVED(inst) + STAGE_STATE;
    return *m == 2 && *s == 9;
}

// after a frame of separate instances (ps2_cur_instance mapped, the others saved): share the world if all are in a
// stage. Returns 1 if it started.
int ps2_shared_try_enter(int instances, void (*select)(int inst))
{
    int i;
#ifdef ONE_WORLD  // only instance 0 runs: the others' own bytes start as its own, with their player number and record
    u32 r;
    if (!in_stage(0))
        return 0;
    {  // players 5-8: the game's link has room for four, so it set up a 4-player stage; their Links are made here, a
       // tile right of player (n - 4)'s (shortcut: the game's player count stays 4; the start tiles come in fours)
        u32 cpu[20];
        memcpy(cpu, (void *)0x0203C000, sizeof(cpu));
        // players 5-8's entries of gUnknown_03006C80 (the mirror at 0x04001680, include/variables.h C80_PLAYER) as
        // players 1-4's: the stage start fills only four (health unk60 0 killed the new Links at once, and with too
        // few rupees to revive them the stage ended: "You don't have enough..."); its Entity pointers (unk70) start
        // empty
        memcpy((void *)0x04001680, &gUnknown_03006C80x, 0x8C);
        memset((void *)(0x04001680 + 0x70), 0, 16);
        memset((void *)0x04001710, 0, 4 * 0x70);  // their 0x70-byte blocks (src/ps2/players.c), as the stage start clears 1-4's
        unsigned short taken[8];  // the tiles Links stand on
        int ntaken = 0;
        for (i = 0; i < 4; i++) {
            u8 *l = *(u8 **)(gUnknown_03006A30 + i * 0x90 + 0x28);
            if (l)  // Entity x, y pixels at +0x32, +0x36
                taken[ntaken++] = (*(u16 *)(l + 0x36) >> 4 & 63) * 64 + (*(u16 *)(l + 0x32) >> 4 & 63);
        }
        for (i = 4; i < instances; i++) {
            u8 *rec = gUnknown_03006A30 + i * 0x90, *src = gUnknown_03006A30 + (i - 4) * 0x90;
            u8 *l = *(u8 **)(src + 0x28);
            if (!l)
                continue;
            memcpy(rec, src, 0x90);  // player (n - 4)'s record as set up by the stage start (Step 68)
            *(u32 *)(rec + 0x2C) = 0;  // its second entity pointer
            {
                int tx, ty;
                start_tile(*(u16 *)(l + 0x32) >> 4 & 63, *(u16 *)(l + 0x36) >> 4 & 63, taken, ntaken, &tx, &ty);
                taken[ntaken++] = ty * 64 + tx;
                sub_08012824(i, tx, ty);  // sets rec + 0x28
            }
        }
        memcpy((void *)0x0203C000, cpu, sizeof(cpu));
    }
    for (i = 1; i < instances; i++) {
        for (r = 0; r < NOVERLAY; r++)
            memcpy(SAVED(i) + sOverlay[r][0], live(sOverlay[r][0]), sOverlay[r][1] - sOverlay[r][0]);
        SAVED(i)[0x40414] = i;  // the player number (gLCDRegisterBuffer; walkthrough step 38)
        *(u32 *)(SAVED(i) + 0x46730) = (u32)gUnknown_03006A30 + i * 0x90;  // gUnknown_03006730: its own record
        *(u32 *)(SAVED(i) + 0x40450) = *(u32 *)(gUnknown_03006A30 + i * 0x90 + 0x28);  // its camera follows its Link
        SAVED(i)[0x30790] = 0;  // a child on the link: only the parent starts packets (gUnknown_02030790.unk0, sub_0800C75C)
        {  // its own keys in the key ring: player 1's copy has them as not yet received (0xC000), which only packets
           // from others fill (sub_0803719C), so the session's sync check (sub_08037300) would wait forever
            u16 *own = (u16 *)ps2_shared_ptr(i, (u32)gUnknown_0200B1D0 - 0x04000000 + 0x48000) + 16 * i;
            for (r = 0; r < 16; r++)
                if (own[r] == 0xC000)
                    own[r] = 0;
        }
    }
    {  // the arrow for player 1's Link, which only the other GBAs create (sub_08052C0C)
        u8 *m = arrow_manager(), *a;
        u32 cpu[20];
        if (m) {
            memcpy(cpu, (void *)0x0203C000, sizeof(cpu));
            if ((a = (u8 *)CreateObject(16, 1, 0))) {
                *(u8 **)(a + 0x54) = m;
                *(u32 *)(a + 0x58) = *(u32 *)(gUnknown_03006A30 + 0x28);
                a[0x18] = instances - 1;  // after the others' (gUnknown_03006C80.unk70 slot)
            }
            memcpy((void *)0x0203C000, cpu, sizeof(cpu));
        }
    }
#else
    for (i = 0; i < instances; i++)
        if (!in_stage(i))
            return 0;
#endif
    select(0);
    sHolder = 0;
    sInstances = instances;
    sNDrawn = 0;
    ps2_gstate_watch = (u32)sub_08003688__base;
    ps2_shared = 1;
    ps2_log("shared: the world runs once from here (%d players)", instances);
    return 1;
}

// after instance 0's frame: back to separate instances if it left the stage. Each other saved block becomes the
// live world with its own overlay. Returns 1 if it ended.
int ps2_shared_try_leave(int instances)
{
    static const u32 used[][2] = {  // the live block's used spans (tlb.c sRegions)
        { 0x00000, 0x40000 }, { 0x40000, 0x48000 }, { 0x48000, 0x48400 }, { 0x4A000, 0x4A400 }, { 0x50000, 0x68000 },
        { 0x70000, 0x70400 }, { 0x49000, 0x49700 },
    };
    int i;
    u32 u, o, r, a, b;
    if (in_stage(0))
        return 0;
#ifdef ONE_WORLD  // the others have no game of their own to go back to
    i = instances;
#else
    i = 1;
#endif
    for (; i < instances; i++)
        for (u = 0; u < sizeof(used) / sizeof(used[0]); u++)
            for (o = used[u][0], r = 0; o < used[u][1]; r++) {  // the gaps between overlay ranges: the world
                a = r < NOVERLAY ? sOverlay[r][0] : used[u][1];
                b = r < NOVERLAY ? sOverlay[r][1] : used[u][1];
                if (a > used[u][1])
                    a = used[u][1];
                if (a > o)
                    memcpy(SAVED(i) + o, live(o), a - o);
                if (b > o)
                    o = b;
            }
    ps2_shared = 0;
    ps2_gstate_watch = 0;
    ps2_log("shared: separate instances again");
    return 1;
}
#else
typedef unsigned int u32;
void ps2_port_keys(void) {}
void ps2_gstate_seen(u32 r0) { (void)r0; }  // the gstate entry watch is never set without the shared world
int ps2_as_player(int p) { return *(volatile unsigned char *)0x03000414 == p; }  // AS_PLAYER: only "is it me?"
void ps2_as_player_end(void) {}
#endif
