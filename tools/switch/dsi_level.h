// A test option: one of the Anniversary Edition's new stages (123-140) in place of every ordinary stage and the room before the first, read from the
// user's own fsae.app and rewritten at load time as GBA data in the unused ROM space past 8 MB (docs/DSi Levels and
// Resolution.md; addresses as tools/dsi_zelmap.py). Included by boot.c.
// shortcut: no tileset animation, forced by option only; for menus and progression, later.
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
// shortcut: the themed item and HUD graphics (zeldat 180, 184, 645) aren't loaded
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

// Link's three sprite sheets: the themed ones are the same size and use the same frame tables, so they are copied over
// the GBA's (gUnknown_0844DD74 + 0x4960, 0x1D780, 0x306E0)
static void lv_theme_sheets(int theme)
{
    static const u32 at[3] = { 0x4526D4, 0x46B4F4, 0x47E454 }, size[3] = { 101920, 77664, 67680 };
    static u8 buf[101920];
    u32 i;
    for (i = 0; i < 3; i++) {
        // the GBA's first sheet is the DSi's normal one exactly: a check that the sheets are where expected
        if (!i && (lv_entry(20, 147, buf, sizeof buf) != size[0] || memcmp(buf, rom + at[0], size[0])))
            die("DSi stage: Link's graphics aren't at %08x", 0x08000000 + at[0]);
        if (lv_entry(20, (theme == 1 ? 640 : 648) + i, buf, sizeof buf) != size[i])
            die("fsae.app: themed sheet %u of the wrong size", i);
        memcpy(rom + at[i], buf, size[i]);
    }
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
static void lv_type_table(u32 gba, u32 entry, u32 size)  // size: the GBA table's
{
    static u8 buf[0x4000];
    u32 n = lv_entry(20, entry, buf, sizeof buf), at, i, v, found = 0;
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
        if (v == gba)
            memcpy(rom + i, &at, 4), found++;
    }
    if (!found)
        die("DSi stage: nothing reads the table at %08x", gba);
}

static int lv_load(const char *path, int stage)
{
    FILE *f = fopen(path, "rb");
    u8 *app;
    u32 d, i, k, pool, count, descAt, tileset;
    int theme;
    long n;
    if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0x4000 || n > (64 << 20) || !(app = malloc(n)))
        return 0;
    rewind(f);
    sLvAppSize = fread(app, 1, n, f);
    sLvApp = app;
    fclose(f);
    if (stage < 123 || stage > 140 || sLvAppSize != (u32)n || memcmp(app + 12, "KQ9E", 4))
        return 0;
    d = lv_a9(0x02103DD4 + 8 * (stage - 123), 4);  // the new stages' pool: {descriptor, flags}
    if (lv_a9(d, 1) != (u32)stage || lv_a9(d + 2, 1))
        return 0;  // not this edition, or it has sub-room slots
    descAt = lv_stage(d);
    tileset = lv_a9(d + 1, 1);  // the DSi picks the look by tileset
    theme = tileset == 7 || tileset == 9 ? 1 : tileset == 8 ? 2 : 0;
    if (theme)
        lv_theme_sheets(theme);
    dsi_stage_stream(stage);
    lv_type_table(0x0814AB24, 639, 6404);
    lv_type_table(0x0814791C, 638, 2 * 6404);
    // the stage map list and the tileset list take over entry LV_SLOT of the GBA's tables
    lv_put(0x08146090 + 4 * LV_SLOT, lv_mapdefs(lv_a9(0x020D7660 + 4 * lv_a9(d, 1), 4), theme), 4);
    lv_put(0x08146078 + 4 * LV_SLOT, lv_mapdefs(lv_a9(0x020D70F0 + 4 * tileset, 4), 0), 4);
    lv_put(0x08146060 + 4 * LV_SLOT, 0, 4);  // no tileset animation
    lv_put(descAt, LV_SLOT | LV_SLOT << 8, 2);
    for (k = 0; k < 4; k++) {  // every stage of the four ordinary pools (gUnknown_0842B8A8, counts 0842B8C0)
        memcpy(&pool, rom + 0x42B8A8 + 4 * k, 4);
        count = rom[0x42B8C0 + 2 * k] | rom[0x42B8C1 + 2 * k] << 8;
        for (i = 0; i < count; i++)
            lv_put(pool + 8 * i, descAt, 4);
    }
    memcpy(&pool, rom + 0x42B8A8 + 4 * 5, 4);  // and the room before the first stage (pool 5, entry 0)
    lv_put(pool, descAt, 4);
    free(app);
    fprintf(stderr, "DSi stage %d loaded (%u bytes)\n", stage, sLvEnd - 0x08800000);
    return 1;
}
