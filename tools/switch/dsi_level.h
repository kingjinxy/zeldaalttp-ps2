// The Anniversary Edition's new stages (123-140), read from the user's own fsae.app and rewritten at load time as GBA
// data in the unused ROM space past 8 MB (docs/DSi Levels and Resolution.md; addresses as tools/dsi_zelmap.py).
// Included by boot.c. A run takes the game's stage picker's three picks as stages s, s+3, s+6 (the DSi's rule;
// s = 123-125 Realm of Memories, 132-134 Hero's Trial), chosen on the stage select (lv_map: always on the Switch,
// --dsi-map on the PC) or forced by --dsi-run. --dsi-level puts one stage in place of every ordinary one, for testing.
// shortcut: no tileset animation.
#define LV_ARM9 0x02004000u
#define LV_SLOT 1  // the GBA tileset and stage map table entries that are repointed

static const u8 *sLvApp;
static u32 sLvAppSize, sLvEnd = 0x08800000;

static u32 lv_at(u32 o, int n)  // n bytes of the file, little-endian
{
    u32 v = 0;
    if (o > sLvAppSize || sLvAppSize - o < (u32)n)
        die("fsae.app: offset %08x out of the file", o);
    while (n--)
        v = v << 8 | sLvApp[o + n];
    return v;
}
static u32 lv_a9(u32 a, int n) { return lv_at(lv_at(0x20, 4) + (a - LV_ARM9), n); }

static u32 lv_alloc(const u8 *data, u32 n)  // into the ROM image; its GBA address
{
    u32 a = sLvEnd;
    if (a - 0x08000000 + n > sizeof rom)
        die("DSi stage: no room for %u bytes", n);
    memcpy(rom + (a & 0xFFFFFF), data, n);
    sLvEnd += (n + 3) & ~3u;
    return a;
}
static void lv_put(u32 a, u32 v, int n) { while (n--) rom[a++ & 0xFFFFFF] = v, v >>= 8; }

// entry i of an archive file (NDS file number), decompressed (LZ type 0x11); returns its length
static u32 lv_entry(u32 file, u32 i, u8 *out, u32 max)
{
    u32 fat = lv_at(0x48, 4), base = lv_at(fat + 8 * file, 4), o = base + lv_at(base + 8 * i, 4),
        f = lv_at(base + 8 * i + 4, 4), n, k = 0;
    if (!(f >> 31)) {
        for (; k < f && k < max; k++)
            out[k] = lv_at(o + k, 1);
        return k;
    }
    n = lv_at(o + 1, 3);
    if (lv_at(o, 1) != 0x11 || n > max)
        die("fsae.app: bad compressed entry %u", i);
    for (o += 4; k < n;) {
        u32 flags = lv_at(o++, 1), bit;
        for (bit = 0x80; bit && k < n; bit >>= 1) {
            u32 b, t, len, off;
            if (!(flags & bit)) {
                out[k++] = lv_at(o++, 1);
                continue;
            }
            b = lv_at(o++, 1), t = b >> 4;
            if (t == 0)
                len = (b & 15) << 4, b = lv_at(o++, 1), len += (b >> 4) + 0x11;
            else if (t == 1)
                len = (b & 15) << 12, len |= lv_at(o++, 1) << 4, b = lv_at(o++, 1), len += (b >> 4) + 0x111;
            else
                len = t + 1;
            off = ((b & 15) << 8 | lv_at(o++, 1)) + 1;
            if (off > k)
                die("fsae.app: bad compressed entry %u", i);
            for (; len && k < n; len--, k++)
                out[k] = out[k - off];
        }
    }
    return n;
}

// One MapDataDefinition record: copy n bytes to dst (16-bit CpuSet in the game)
static void lv_record(u32 *list, int *count, const u8 *data, u32 n, u32 dst)
{
    u32 *r = list + 3 * (*count)++;
    r[0] = (lv_alloc(data, n) - 0x0854F7E8) | 0x80000000;
    r[1] = dst;
    r[2] = n;
}

// The Realm of Memories looks (docs/DSi Levels and Resolution.md): 1 NES, 2 Link's Awakening, 0 the GBA's own.
// Palettes: the DSi's sprite palette group 2 with each entry swapped for the theme's: {entry, first sprite palette, count}.
static void lv_theme_palettes(u32 *list, int *count, int theme)
{
    static const u8 p[2][3][3] = { { { 79, 0, 16 }, { 77, 0, 5 }, { 72, 7, 4 } },
                                   { { 90, 0, 16 }, { 88, 0, 5 }, { 83, 7, 4 } } };
    static u8 buf[0x400];
    int i;
    for (i = 0; i < 3; i++) {
        const u8 *r = p[theme - 1][i];
        if (lv_entry(20, r[0], buf, sizeof buf) < r[2] * 32u)
            die("fsae.app: palette entry %u too short", r[0]);
        lv_record(list, count, buf, r[2] * 32, 0x020163D0 + (16 + r[1]) * 32);
    }
}

// Link's three sprite sheets and the item sheet (zeldat 180, themed 643 / 651: hearts, rupees, keys; the DSi's remap
// table 0x020CF904 also names 184 and 645, palettes the same in every theme): the themed ones are the same size and use the same frame tables, so they are copied over
// the GBA's (gUnknown_0844DD74 + 0x4960, 0x1D780, 0x306E0). Theme 0 puts the GBA's back.
static void lv_theme_sheets(int theme)
{
    static const u32 at[4] = { 0x4526D4, 0x46B4F4, 0x47E454, 0x49AC28 }, size[4] = { 101920, 77664, 67680, 8192 };
    static u8 buf[101920], gba[101920 + 77664 + 67680 + 8192];
    static int saved, now;
    u32 i, o;
    if (theme == now)
        return;
    for (i = o = 0; i < 4; o += size[i++]) {
        if (!saved) {
            // the GBA's first sheet is the DSi's normal one exactly: a check that the sheets are where expected
            if (!i && (lv_entry(20, 147, buf, sizeof buf) != size[0] || memcmp(buf, rom + at[0], size[0])))
                die("DSi stage: Link's graphics aren't at %08x", 0x08000000 + at[0]);
            memcpy(gba + o, rom + at[i], size[i]);
        }
        if (theme && lv_entry(20, i < 3 ? (theme == 1 ? 640 : 648) + i : theme == 1 ? 643 : 651, buf, sizeof buf) != size[i])
            die("fsae.app: themed sheet %u of the wrong size", i);
        memcpy(rom + at[i], theme ? buf : gba + o, size[i]);
    }
    saved = 1;
    now = theme;
}

// A DSi list of {entry word A | bit 31 = more, destination, size word}, as a GBA one
static u32 lv_mapdefs(u32 a, int theme)  // theme: add its sprite palettes
{
    static const u32 to[][2] = {  // DSi destination, GBA's: tiles; metatile types and tiles of the two layers; maps
        { 0x06008000, 0x06000000 }, { 0x0600C000, 0x06004000 }, { 0x06010000, 0x06008000 }, { 0x06003000, 0x0600F000 },  // (the last: a screen block)
        { 0x0215DF84, 0x02024024 }, { 0x02168F88, 0x02010324 },
        { 0x0215FF84, 0x02026024 }, { 0x0216AF88, 0x02012324 }, { 0x02138780, 0x02038000 }, { 0x0213A780, 0x0203A000 },
    };
    static u8 buf[0x10000];
    u32 list[3 * 64], A, dst, i, n;
    int count = 0;
    do {
        A = lv_a9(a, 4), dst = lv_a9(a + 4, 4), a += 12;
        if (dst) {
            for (i = 0; i < sizeof to / sizeof to[0] && to[i][0] != dst; i++)
                ;
            if (i == sizeof to / sizeof to[0])
                die("DSi stage: unknown destination %08x", dst);
            n = lv_entry(24, (A & 0x7FFFFFFF) >> 1, buf, sizeof buf);
            lv_record(list, &count, buf, n, to[i][1]);
        } else {  // a palette group: {u16 zeldat entry | offset / 16 << 8, u8 palette, u8 count | more}
            u32 q = lv_a9(0x021039B8 + 4 * (A & 0xFFFF), 4), h, num, f;
            do {
                h = lv_a9(q, 2), num = lv_a9(q + 2, 1) & 15, f = lv_a9(q + 3, 1), q += 4;
                n = lv_entry(20, h & 0xFF, buf, sizeof buf);
                i = (f & 15 ? f & 15 : 16) * 32;
                if (i > (16 - num) * 32)
                    i = (16 - num) * 32;
                if ((h >> 8) * 16 + i > n)
                    die("DSi stage: palette past its entry (%u)", h);
                lv_record(list, &count, buf + (h >> 8) * 16, i, 0x020163D0 + num * 32);  // gPaletteBuf2
            } while (f & 0x80 && count < 60);
        }
    } while (A >> 31 && count < 60);
    if (theme)
        lv_theme_palettes(list, &count, theme);
    memset(buf, 0xFF, 4);
    lv_record(list, &count, buf, 4, 0x0200B310);  // gUnknown_0200B310: upload every palette
    list[3 * (count - 1)] &= 0x7FFFFFFF;
    return lv_alloc((const u8 *)list, 12 * count);
}

// The stage's descriptor, layer table and the lists it points to lie together in the ARM9 binary: copy that block whole
// and shift the pointers (only the descriptor and the table hold any). The table is longer than the GBA's 8 common
// entries (objects name further lists by index): it ends where entry 0's list starts. Returns the new descriptor.
static u32 lv_stage(u32 d)
{
    static u8 buf[0x10000];
    u32 t = lv_a9(d + 20, 4), count = (lv_a9(t, 4) - t) / 4, lo = d < t ? d : t, hi = d + 24, i, v, at;
    if (count < 8 || count > 128)
        die("DSi stage: no layer table at %08x", t);
    for (i = 0; i < count; i++) {
        v = lv_a9(t + 4 * i, 4);
        if (v >> 20 == d >> 20) {  // a pointer; other entries are values
            lo = v < lo ? v : lo;
            hi = v > hi ? v : hi;
        }
    }
    hi += 0x400;  // the last list
    if (hi - lo > sizeof buf)
        die("DSi stage: data spread over %u bytes", hi - lo);
    for (i = 0; i < hi - lo; i++)
        buf[i] = lv_a9(lo + i, 1);
    at = lv_alloc(buf, hi - lo);
    for (i = 0; i < count; i++) {
        v = lv_a9(t + 4 * i, 4);
        if (v >> 20 == d >> 20)
            lv_put(at + (t - lo) + 4 * i, v - lo + at, 4);
    }
    lv_put(at + (d - lo) + 20, t - lo + at, 4);
    return at + (d - lo);
}

// What each metatile type is: the Anniversary Edition's two tables are longer than the GBA's and differ inside it, so
// every ROM word naming a GBA table is pointed at the DSi's. zeldat.bin entry 639: collision (u8, for
// gUnknown_0814AB24); entry 638: floor behaviour (u16, for gUnknown_08147900 + 0x1C), renumbered to the GBA's behaviours.
static struct { u32 at, gba, dsi; } sLvPatch[32];
static int sLvPatches;

static void lv_type_table(u32 gba, u32 entry, u32 size)  // size: the GBA table's
{
    static u8 buf[0x4000];
    u32 n = lv_entry(20, entry, buf, sizeof buf), at, i, v;
    int first = sLvPatches;
    if (n < size)
        die("fsae.app: type table of %u bytes", n);
    if (entry == 638)  // the DSi's behaviour numbers: a new one at 18, every GBA number from 18 up one higher; back to the GBA's
        for (i = 0; i + 1 < n; i += 2) {
            u32 b = buf[i] | buf[i + 1] << 8;
            b = b == 18 ? 0 : b > 18 ? b - 1 : b;  // shortcut: the 10 tiles with the new behaviour 18 get none; when known, give it a place
            buf[i] = b, buf[i + 1] = b >> 8;
        }
    at = lv_alloc(buf, n);
    for (i = 0; i < 0x800000; i += 4) {
        memcpy(&v, rom + i, 4);
        if (v == gba) {
            if (sLvPatches == sizeof sLvPatch / sizeof sLvPatch[0])
                die("DSi stage: too many readers of the type table at %08x", gba);
            sLvPatch[sLvPatches].at = i, sLvPatch[sLvPatches].gba = gba, sLvPatch[sLvPatches++].dsi = at;
        }
    }
    if (sLvPatches == first)
        die("DSi stage: nothing reads the table at %08x", gba);
}

static int sLvRun;  // a run's first stage, 0: none
static int sLvForced, sLvMap;  // --dsi-level; the two areas are on the stage select

static int lv_open(const char *path)  // fsae.app, kept
{
    FILE *f = fopen(path, "rb");
    u8 *app;
    long n;
    if (!f)
        return 0;
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0x4000 || n > (64 << 20) || !(app = malloc(n))) {
        fclose(f);
        return 0;
    }
    rewind(f);
    sLvAppSize = fread(app, 1, n, f);
    sLvApp = app;
    fclose(f);
    return sLvAppSize == (u32)n && !memcmp(app + 12, "KQ9E", 4);
}

// Puts stage 123-140 in the GBA's tables, or with 0 puts the GBA's own back. Returns the stage's {descriptor, flags}
// pool entry; 0 for stage 0 or a stage that can't be used.
static u32 lv_pick(int stage)
{
    static struct { u32 entry, maps, tiles; int theme; } done[18];
    static u32 gba[3];
    static const u32 slot[3] = { 0x08146090 + 4 * LV_SLOT, 0x08146078 + 4 * LV_SLOT, 0x08146060 + 4 * LV_SLOT };
    static int saved;
    int i, k = stage - 123;
    if (!saved)
        for (i = 0; i < 3; i++)
            memcpy(&gba[i], rom + (slot[i] & 0xFFFFFF), 4);
    saved = 1;
    if (k >= 0 && k < 18 && !done[k].entry) {  // the first time: copy it in
        u32 d = lv_a9(0x02103DD4 + 8 * k, 4), descAt, tileset, e[2];  // the new stages' pool: {descriptor, flags}
        int theme;
        if (lv_a9(d, 1) != (u32)stage || lv_a9(d + 2, 1))
            return 0;  // not this edition, or it has sub-room slots
        descAt = lv_stage(d);
        tileset = lv_a9(d + 1, 1);  // the DSi picks the look by tileset
        theme = tileset == 7 || tileset == 9 ? 1 : tileset == 8 ? 2 : 0;
        done[k].theme = theme;
        done[k].maps = lv_mapdefs(lv_a9(0x020D7660 + 4 * lv_a9(d, 1), 4), theme);
        done[k].tiles = lv_mapdefs(lv_a9(0x020D70F0 + 4 * tileset, 4), 0);
        lv_put(descAt, LV_SLOT | LV_SLOT << 8, 2);
        e[0] = descAt, e[1] = 0;
        done[k].entry = lv_alloc((const u8 *)e, 8);
        fprintf(stderr, "DSi stage %d loaded (%u bytes)\n", stage, sLvEnd - 0x08800000);
    }
    if (k < 0 || k >= 18)
        stage = 0;
    if (stage && !sLvPatches) {
        lv_type_table(0x0814AB24, 639, 6404);
        lv_type_table(0x0814791C, 638, 2 * 6404);
    }
    for (i = 0; i < sLvPatches; i++)
        memcpy(rom + sLvPatch[i].at, stage ? &sLvPatch[i].dsi : &sLvPatch[i].gba, 4);
    lv_put(slot[0], stage ? done[k].maps : gba[0], 4);
    lv_put(slot[1], stage ? done[k].tiles : gba[1], 4);
    lv_put(slot[2], stage ? 0 : gba[2], 4);  // no tileset animation
    if (stage || sLvApp)
        lv_theme_sheets(stage ? done[k].theme : 0);
    dsi_stage_stream(stage);
    return stage ? done[k].entry : 0;
}

// The port's hook in sub_080133D0 (src/file_select.c), before the game's own stage picker: r0 = the pool entry of the
// run's next stage, or 0 for the picker's choice (no run, or the special modes, gUnknown_03006C80.unk2).
// shortcut: the run's third stage comes where the GBA's boss does (the DSi's new areas have no boss table entry); how
// the DSi ends a run isn't checked.
void gs_hook_ps2_dsi_stage(u32 e)
{
    (void)e;
    gCpu.r[0] = 0;
    if (sLvRun && !R8(0x03006C82))
        gCpu.r[0] = lv_pick(sLvRun + 3 * (R8(0x03006C84) % 3));
    else if (sLvApp && !sLvForced)
        lv_pick(0);
    gCpu.r[15] = gCpu.r[14];
}

// r0 = 1 while a Realm of Memories or Hero's Trial run is on (src/fs_game.c: no boss, three stages)
void gs_hook_ps2_dsi_run_on(u32 e)
{
    (void)e;
    gCpu.r[0] = sLvRun != 0;
    gCpu.r[15] = gCpu.r[14];
}

// The stage select (src/rom2a.c): the user chose entry sel | door << 8; 5 and 6 are the DSi's areas, with the left,
// middle or right door.
void gs_hook_ps2_dsi_run(u32 e)
{
    static const u8 run[4] = { 0, 2, 1 };  // as the DSi (ARM9 0x0202B4E4): the middle door is its third run
    u32 sel = gCpu.r[0] & 0xFF, door = run[gCpu.r[0] >> 8 & 3];
    (void)e;
    if (sLvMap)
        sLvRun = sel == 5 ? 123 + door : sel == 6 ? 132 + door : 0;
    gCpu.r[15] = gCpu.r[14];
}

// The DSi's "Choose a Door" screen (its graphics group 41 for the Realm of Memories, 40 for Hero's Trial), cut from
// 256x192 to the GBA's 240x160: 8 columns off each side and the bottom 32 rows. Put together once, as pictures.
// The crop may change (user, 2026-12-11: this one over a centred one, 16 rows top and bottom, for now); the Links, once
// drawn, stand near the bottom edge.
// shortcut: no Links, no B/A buttons, no wings by the middle door, arrows drawn plainly; all three doors always open
static u32 sLvDoor[2][160 * 240], sLvRing[4][32 * 32];  // 0: transparent

static u32 lv_colour(const u8 *clr, int i)
{
    u32 c = clr[2 * i] | clr[2 * i + 1] << 8;
    return 0xFF000000u | (c & 31) << 3 | (c >> 5 & 31) << 11 | (c >> 10 & 31) << 19;
}

// a 4bpp sprite of 32x32 (1D tiles) at (x, y) of a 240x160 picture, or of a 32x32 one
static void lv_sprite(u32 *to, int w, int h, const u8 *tiles, const u8 *clr, int x, int y)
{
    int i, j;
    for (j = 0; j < 32; j++)
        for (i = 0; i < 32; i++) {
            int v = tiles[((j & ~7) * 4 + (i & ~7)) * 4 + (j & 7) * 4 + (i & 7) / 2] >> (i & 1) * 4 & 15;
            if (v && x + i >= 0 && x + i < w && y + j >= 0 && y + j < h)
                to[(y + j) * w + x + i] = lv_colour(clr, v);
        }
}

static void lv_get(u32 file, u32 entry, u8 *to, u32 max, u32 size)
{
    if (lv_entry(file, entry, to, max) < size)
        die("fsae.app: door screen entry %u too short", entry);
}

static void lv_doors(void)
{
    static const struct { u16 tiles, map, clr, doors; } area[2] = { { 500, 501, 68, 496 }, { 498, 499, 67, 497 } };
    static const struct { u8 sprite, clr, x, y; } door[7] = {  // OBJ palettes: gold, pale, silver
        { 0, 4, 80, 57 }, { 1, 4, 80, 89 }, { 4, 2, 112, 25 }, { 5, 2, 112, 57 }, { 6, 2, 112, 89 }, { 2, 3, 144, 57 },
        { 3, 3, 144, 89 },
    };
    static u8 tiles[0x8000], map[0x800], bgPal[0x200], objPal[0x200], doors[0x2000], banner[0xC00], ring[0x1800];
    int a, i, k, x, y;
    lv_get(20, 66, objPal, sizeof objPal, 0x200);
    lv_get(21, 15, banner, sizeof banner, 0xC00);
    lv_get(21, 16, ring, sizeof ring, 0x800);
    for (a = 0; a < 2; a++) {
        lv_get(20, area[a].tiles, tiles, sizeof tiles, 0x8000);
        lv_get(20, area[a].clr, bgPal, sizeof bgPal, 0x200);
        for (x = 0; x < 240 * 160; x++)
            sLvDoor[a][x] = lv_colour(bgPal, 0);  // the backdrop
        for (k = 0; k < 3; k++) {  // back to front
            lv_get(20, k == 0 ? 491 : k == 1 ? 492 : area[a].map, map, sizeof map, 0x600);
            for (y = 0; y < 160; y++)
                for (x = 0; x < 240; x++) {
                    u32 e = map[2 * (32 * (y / 8) + (x + 8) / 8)] | map[2 * (32 * (y / 8) + (x + 8) / 8) + 1] << 8;
                    int px = (x + 8) % 8 ^ (e & 0x400 ? 7 : 0), py = y % 8 ^ (e & 0x800 ? 7 : 0),
                        v = tiles[(e & 1023) * 32 + py * 4 + px / 2] >> (px & 1) * 4 & 15;
                    if (v)
                        sLvDoor[a][240 * y + x] = lv_colour(bgPal, 16 * (e >> 12) + v);
                }
        }
        // the closed doors: 495's, with the area's own over its first half
        lv_get(20, 495, doors, sizeof doors, 0x2000);
        lv_get(20, area[a].doors, doors, sizeof doors, 0x1000);
        for (i = 0; i < 7; i++)
            lv_sprite(sLvDoor[a], 240, 160, doors + 512 * door[i].sprite, objPal + 32 * door[i].clr, door[i].x - 8, door[i].y);
        for (i = 0; i < 6; i++)  // "Choose a Door"
            lv_sprite(sLvDoor[a], 240, i == 5 ? 16 : 160, banner + 512 * i, objPal + 32 * 15, 32 + 32 * i, 0);
    }
    for (i = 0; i < 4; i++)  // the cursor's ring, four frames
        lv_sprite(sLvRing[i], 32, 32, ring + 512 * i, objPal, 0, 0);
}

// Over a player's picture while the stage select's door screen is open
static void lv_overlay(void)
{
    static const u8 cx[3] = { 88, 120, 152 }, cy[3] = { 74, 43, 74 };  // the doors' emblems
    int sel, door, area, i, x, y, frame;
    sel = R8(0x02016D68), door = R8(0x02016D69) - 1;
    if (!sLvMap || R8(0x03006D10) != 5 || (R8(0x03005050) != 4 && R8(0x03005050) != 5) || sel < 5 || sel > 6 ||
        door < 0 || door > 2)
        return;
    area = sel - 5;
    frame = sFrame / 8 & 3;
    for (y = 0; y < 160; y++)
        memcpy(&G->pixels[256 * y], &sLvDoor[area][240 * y], 240 * 4);
    int x0 = 32, x1 = 0, y0 = 32, y1 = 0;  // the ring doesn't fill its sprite: centre what it draws
    for (y = 0; y < 32; y++)
        for (x = 0; x < 32; x++)
            if (sLvRing[frame][32 * y + x]) {
                x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1;
                y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
            }
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
            if (sLvRing[frame][32 * y + x])
                G->pixels[256 * (cy[door] + y - (y0 + y1) / 2) + cx[door] + x - (x0 + x1) / 2] = sLvRing[frame][32 * y + x];
    for (i = 0; i < 7; i++)  // arrows either side
        for (y = -i / 2 - 0; y <= i / 2; y++) {
            G->pixels[256 * (cy[door] + y) + cx[door] - 23 + i] = 0xFFF8F850u;
            G->pixels[256 * (cy[door] + y) + cx[door] + 22 - i] = 0xFFF8F850u;
        }
}

// The DSi's world map on the stage select: its tiles, the layer with the Triforce and Hero's Trial's tower (both
// unlocked), its palette, Sea of Trees' sprites and the two areas' names (zeldat 447, 453, 51, 462; zeldat_us_en 8, 9),
// over the GBA's.
// shortcut: always unlocked; the banners are English whatever the game's language
static void lv_doors(void);

static int lv_map(const char *path)
{
    static const struct { u32 dst, entry, size; } to[3] = {
        { 0x06000000, 447, 0x8000 }, { 0x0600F000, 453, 0x800 }, { 0x0201B590, 462, 10752 },
    };
    static u8 buf[0x8000];
    u32 g, w, src, at, block[3], i, n, found = 0;
    if (!lv_open(path))
        return 0;
    memcpy(&g, rom + 0x4297F8 + 4 * 20, 4);  // gfx group 20: {source offset | flags << 24, destination, size}
    do {
        u32 dst;
        memcpy(&w, rom + (g & 0xFFFFFF), 4);
        memcpy(&dst, rom + (g & 0xFFFFFF) + 4, 4);
        // tiles, the third tilemap, and Sea of Trees' sprites (redrawn around the new landmarks)
        for (i = 0; i < 3 && dst != to[i].dst; i++)
            ;
        if (i < 3) {
            n = lv_entry(20, to[i].entry, buf, sizeof buf);
            if (n != to[i].size)
                die("fsae.app: map graphics of %u bytes", n);
            at = lv_alloc(buf, n);
            src = (at - 0x0844DD74) | (w & 0xFF000000);
            lv_put(g, src, 4);
            lv_put(g + 8, n, 4);  // a plain copy (bit 31 would mean LZ77)
            found++;
        }
        g += 12;
    } while (w >> 31);
    if (found != 3 || lv_entry(20, 51, buf, sizeof buf) != 512)
        die("DSi stage: the stage select isn't where expected (%u)", found);
    memcpy(rom + 0x44DD74 + 0x1DC0, buf, 512);  // palette group 15's background palettes
    block[0] = 1;
    for (i = 0; i < 2; i++) {
        if (lv_entry(21, 8 + i, buf, sizeof buf) != 0x800)
            die("fsae.app: area name %u of the wrong size", i);
        block[1 + i] = lv_alloc(buf, 0x800);
    }
    memcpy(rom + 0x7E1000, block, sizeof block);
    lv_doors();
    sLvMap = 1;
    return 1;
}

static int lv_run(const char *path, int stage)  // stage: 123-125 or 132-134
{
    if (!((stage >= 123 && stage <= 125) || (stage >= 132 && stage <= 134)) || !lv_open(path))
        return 0;
    sLvRun = stage;
    return 1;
}

static int lv_load(const char *path, int stage)  // one stage in place of every ordinary one
{
    u32 entry, descAt, i, k, pool, count;
    if (stage < 123 || stage > 140 || !lv_open(path) || !(entry = lv_pick(stage)))
        return 0;
    sLvForced = 1;
    memcpy(&descAt, rom + (entry & 0xFFFFFF), 4);
    for (k = 0; k < 4; k++) {  // every stage of the four ordinary pools (gUnknown_0842B8A8, counts 0842B8C0)
        memcpy(&pool, rom + 0x42B8A8 + 4 * k, 4);
        count = rom[0x42B8C0 + 2 * k] | rom[0x42B8C1 + 2 * k] << 8;
        for (i = 0; i < count; i++)
            lv_put(pool + 8 * i, descAt, 4);
    }
    memcpy(&pool, rom + 0x42B8A8 + 4 * 5, 4);  // and the room before the first stage (pool 5, entry 0)
    lv_put(pool, descAt, 4);
    return 1;
}
