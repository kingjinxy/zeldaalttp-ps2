// The DSi Anniversary Edition's music, as an alternative to the GBA's (--dsi FILE; the Switch: fsae.app next to
// port.gba): tools/dsi_music.py's player in C, following the game's own music player. Everything is read from the
// user's file at run time. Included by mixer.h.
// Following (dsi_follow, once a frame): the GBA player that plays songs 400-441 says which song, and its restarts,
// pause, stop, fade-out and tempo are carried over; its tracks' channels are silenced (dsi_owns), the effects stay.
// shortcut: the game's per-track volume and pitch changes to a song aren't carried over; vibrato's depth scale is
// estimated (the DS curve isn't checked); no portamento, sweep, variables or random commands (the songs don't use them).
#include <math.h>

#define DSI_TICK (64 * 2728 / 33513982.0)  // the player's period, 5.2 ms
#define DSI_VOICES 64  // the DS has 16 channels; more here, so long releases don't cost notes
#define DSI_SLOTS 4    // one sequence for each GBA music player that carries songs 400-441: 1, 2, 30, 31
#define DSI_TRACKS 16

static struct { short *s; int n, loop; u32 rate; } sDsiWave[4][256];
static const u8 *sSdat;
static u32 sSdatSize;
static int sDsi;  // chosen (and loaded)
static const u8 *sDsiRom;
static u32 sDsiRomSize;

// DSi stages 123-131 play a recording in place of the stage's song, 408: sStream.name, set by the stage loader
// (dsi_stage_stream), decoded from the user's file when the song first starts.
static struct {
    const char *name, *loaded;
    short *s;
    u32 n, loop, end, rate;
    int vol, on;
    double pos;
} sStream;

// A Realm of Memories stage turns "DSi music" on whatever the sound choice is (its songs exist only there); the choice
// comes back with the next other stage, or at the stage select (dsi_follow).
static int sStreamForced, sStreamHQ;
static void dsi_stop_all(void);

static void dsi_stream_unforce(void)
{
    if (!sStreamForced)
        return;
    sStreamForced = 0;
    sDsi = 0, sHQ = sStreamHQ, sCgbMute = 0;
    dsi_stop_all();
}

static void dsi_stage_stream(int stage)
{
    // the DSi game's table by stage (ARM9 0x02103696, songs 491-497)
    static const char *const names[9] = { "tri_gnd", "yum_fie", "zelda_gnd", "tri_cas", "yum_dng", "zelda_gnd",
                                          "tri_gnd", "yum_tal", "zelda_und" };
    sStream.name = stage >= 123 && stage <= 131 ? names[stage - 123] : NULL;
    if (!sStream.name)
        dsi_stream_unforce();
    else if (sSdat && !sDsi)  // sSdat: fsae.app's sound data was loaded
        sStreamForced = 1, sStreamHQ = sHQ, sDsi = sHQ = 1;
}

struct DsiTrack {
    u32 pc, stack[4], loopAt[4];
    int used, done, wait, program, volume, expression, master, pan, bend, bendRange, transpose, noteWait, sp, nloop,
        loopLeft[4], env[4], modDepth, modSpeed, modRange, modDelay, modType;
};

static struct DsiSlot {
    struct DsiTrack track[DSI_TRACKS];
    u32 data, bank;
    int vol, tempo, counter, song, paused;
    float gain;  // the game's fade-out
    // the GBA player it follows, and what was last seen there
    u32 mp, tracks, tracksEnd, header, clock, gbaTempo;
} sDsiSlot[DSI_SLOTS], *S = sDsiSlot;  // S: the one being started, stepped or mixed

static struct DsiVoice {
    const short *s;
    int on, n, loop, key, root, velocity, pan, ticks, state, env, attack, decay, sustain, release, modWait;
    u32 modPhase;
    double pos, rate;
    float last[2];
    struct DsiTrack *t;
    struct DsiSlot *slot;
} sDsiVoice[DSI_VOICES];

static float sDsiBlock[512][2];
static int sDsiLen, sDsiRead;
static double sDsiPos;

static u32 d16(u32 o) { return sSdat[o] | sSdat[o + 1] << 8; }
static u32 d32(u32 o) { return d16(o) | d16(o + 2) << 16; }

// entry i of INFO table t (0 sequences, 2 banks, 3 wave archives): its offset, 0 none
static u32 dsi_info(int t, u32 i)
{
    u32 info = d32(0x18), table = info + d32(info + 8 + 4 * t), o;
    if (i >= d32(table))
        return 0;
    o = d32(table + 4 + 4 * i);
    return o ? info + o : 0;
}
static u32 dsi_file(u32 id) { return d32(d32(0x20) + 12 + 16 * id); }

// a song number's sequence entry: the one named BGM_SNDnnn
static u32 dsi_song(int song)
{
    u32 symb = d32(0x10), names = symb + d32(symb + 8), i;
    char want[16];
    snprintf(want, sizeof want, "BGM_SND%d", song);
    for (i = 0; i < d32(names); i++) {
        u32 o = d32(names + 4 + 4 * i);
        if (o && !strcmp((const char *)sSdat + symb + o, want))
            return dsi_info(0, i);
    }
    return 0;
}

static int dsi_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    u8 *rom;
    long size, i;
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    rewind(f);
    rom = size > 0 && size < (64 << 20) ? malloc(size) : NULL;
    if (!rom || fread(rom, 1, size, f) != (size_t)size)
        size = 0;
    fclose(f);
    for (i = 0; i + 64 < size; i += 4)
        if (!memcmp(rom + i, "SDAT\xff\xfe\x00\x01", 8)) {
            sSdatSize = rom[i + 8] | rom[i + 9] << 8 | rom[i + 10] << 16 | (u32)rom[i + 11] << 24;
            if (i + sSdatSize <= (u32)size) {
                sDsiRom = rom, sDsiRomSize = size;
                sSdat = rom + i;
                return 1;
            }
        }
    free(rom);
    return 0;
}

static u32 rom32(u32 o) { return o + 4 <= sDsiRomSize ? sDsiRom[o] | sDsiRom[o + 1] << 8 | sDsiRom[o + 2] << 16 | (u32)sDsiRom[o + 3] << 24 : 0; }

// a file in the ROM's root directory: its offset, and its size in *size; 0 none
static u32 dsi_rom_file(const char *name, u32 *size)
{
    u32 fnt = rom32(0x40), fat = rom32(0x48), o = fnt + rom32(fnt), id = rom32(fnt + 4) & 0xFFFF;
    while (o < sDsiRomSize && sDsiRom[o]) {
        u32 len = sDsiRom[o] & 127, dir = sDsiRom[o] & 128;
        if (o + 1 + len > sDsiRomSize)
            break;
        if (!dir && len == strlen(name) && !memcmp(sDsiRom + o + 1, name, len)) {
            u32 a = rom32(fat + 8 * id), b = rom32(fat + 8 * id + 4);
            *size = b - a;
            return a < b && b <= sDsiRomSize ? a : 0;
        }
        id += !dir;
        o += 1 + len + (dir ? 2 : 0);
    }
    return 0;
}

static const short sImaSteps[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
    118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767 };

// decode sStream.name: its entry in knife_sound.bin gives {loop start, loop end (samples), rate, -, volume, .., format}
// and the name at +21; format 2 is IMA ADPCM (mono, low nibble first, no header), 0 signed 8-bit
static int dsi_stream_load(void)
{
    char file[32];
    u32 tab, tabSize, data, size, o, k, n, e = 0;
    int pred = 0, index = 0, adpcm;
    if (sStream.loaded == sStream.name)
        return sStream.s != NULL;
    sStream.loaded = sStream.name;
    free(sStream.s), sStream.s = NULL;
    snprintf(file, sizeof file, "\\%s.wave", sStream.name);
    if (!(tab = dsi_rom_file("knife_sound.bin", &tabSize)) || !(data = dsi_rom_file(file + 1, &size)))
        return 0;
    for (o = 21; o + strlen(file) < tabSize && !e; o++)
        if (!memcmp(sDsiRom + tab + o, file, strlen(file) + 1))
            e = tab + o - 21;
    if (!e)
        return 0;
    adpcm = sDsiRom[e + 19] == 2;
    n = adpcm ? 2 * size : size;
    sStream.loop = rom32(e), sStream.end = rom32(e + 4), sStream.rate = rom32(e + 8), sStream.vol = sDsiRom[e + 16];
    if (sStream.end > n)
        sStream.end = n;
    if (sStream.loop >= sStream.end || !sStream.rate || !(sStream.s = malloc(n * 2)))
        return 0;
    for (k = 0; k < n; k++) {
        if (adpcm) {
            int nib = sDsiRom[data + k / 2] >> (k & 1) * 4 & 15, step = sImaSteps[index];
            int diff = (step >> 3) + (nib & 4 ? step : 0) + (nib & 2 ? step >> 1 : 0) + (nib & 1 ? step >> 2 : 0);
            pred += nib & 8 ? -diff : diff;
            pred = pred > 32767 ? 32767 : pred < -32767 ? -32767 : pred;
            index += (nib & 7) < 4 ? -1 : ((nib & 7) - 3) * 2;
            index = index < 0 ? 0 : index > 88 ? 88 : index;
            sStream.s[k] = pred;
        } else
            sStream.s[k] = (signed char)sDsiRom[data + k] * 256;
    }
    fprintf(stderr, "DSi stream %s: %u samples, loop %u-%u at %u Hz\n", sStream.name, n, sStream.loop, sStream.end,
            sStream.rate);
    return 1;
}

static int dsi_wave(int arc, int i)  // decode wave i of archive arc once
{
    static const short steps[89] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
        118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
        1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
        6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
        32767 };
    u32 e, a, p, type, start, len, raw, k, n;
    short *s;
    if (arc >= 4 || i >= 256)
        return 0;
    if (sDsiWave[arc][i].s)
        return 1;
    if (!(e = dsi_info(3, arc)))
        return 0;
    a = dsi_file(d16(e));
    if ((u32)i >= d32(a + 0x38))
        return 0;
    p = a + d32(a + 0x3C + 4 * i);
    type = sSdat[p];
    start = d16(p + 6) * 4, len = d32(p + 8) * 4, raw = p + 12;
    if (raw + start + len > sSdatSize)
        return 0;
    n = type == 0 ? start + len : type == 1 ? (start + len) / 2 : (start + len - 4) * 2;
    if (!n || !(s = malloc(n * 2)))
        return 0;
    if (type == 0)
        for (k = 0; k < n; k++)
            s[k] = (signed char)sSdat[raw + k] * 256;
    else if (type == 1)
        for (k = 0; k < n; k++)
            s[k] = (short)d16(raw + 2 * k);
    else {
        int pred = (short)d16(raw), index = sSdat[raw + 2] > 88 ? 88 : sSdat[raw + 2];
        for (k = 0; k < n; k++) {
            int nib = sSdat[raw + 4 + k / 2] >> (4 * (k & 1)) & 15, step = steps[index];
            int diff = (step >> 3) + (nib & 4 ? step : 0) + (nib & 2 ? step >> 1 : 0) + (nib & 1 ? step >> 2 : 0);
            pred = nib & 8 ? (pred - diff < -32767 ? -32767 : pred - diff) : (pred + diff > 32767 ? 32767 : pred + diff);
            index += (nib & 7) < 4 ? -1 : 2 * (nib & 7) - 6;
            index = index < 0 ? 0 : index > 88 ? 88 : index;
            s[k] = pred;
        }
    }
    sDsiWave[arc][i].s = s;
    sDsiWave[arc][i].n = n;
    sDsiWave[arc][i].loop = !sSdat[p + 1] ? -1 : type == 0 ? (int)start : type == 1 ? (int)start / 2 : (int)(start - 4) * 2;
    sDsiWave[arc][i].rate = d16(p + 2);
    return 1;
}

static double dsi_db(int x)  // a 0-127 volume in tenths of a decibel
{
    double v = x <= 0 ? -723 : 400 * log10((x > 127 ? 127 : x) / 127.0);
    return v < -723 ? -723 : v;
}
static int dsi_rate(int r) { return r == 127 ? 0xFFFF : r == 126 ? 0x3C00 : r < 50 ? 2 * r + 1 : 0x1E00 / (126 - r); }

static void dsi_note(struct DsiTrack *t, int key, int velocity, int length)
{
    static const u8 attacks[19] = { 0, 1, 5, 14, 26, 38, 51, 63, 73, 84, 92, 100, 109, 116, 123, 127, 132, 137, 143 };
    static short pulse[8][8], noise[32767];
    u32 e = dsi_info(2, S->bank), b, off, type;
    int i, arc, wave, adsr[4];
    struct DsiVoice *v = sDsiVoice;
    if (!e)
        return;
    b = dsi_file(d16(e));
    if ((u32)t->program >= d32(b + 0x38))
        return;
    type = sSdat[b + 0x3C + 4 * t->program];
    off = b + d16(b + 0x3D + 4 * t->program);
    if (type == 16) {  // a drum set
        int lo = sSdat[off], hi = sSdat[off + 1];
        if (key < lo || key > hi)
            return;
        off += 2 + 12 * (key - lo);
        type = d16(off), off += 2;
    } else if (type == 17) {  // key split
        int r;
        for (r = 0; r < 7 && key > sSdat[off + r]; r++)
            ;
        off += 8 + 12 * r;
        type = d16(off), off += 2;
    }
    if (type < 1 || type > 3)
        return;
    for (i = 0; i < DSI_VOICES && v->on; i++, v++)
        ;
    if (i == DSI_VOICES) {  // full: the quietest note that's fading out makes way
        struct DsiVoice *q = NULL;
        for (i = 0; i < DSI_VOICES; i++)
            if (sDsiVoice[i].state == 3 && (!q || sDsiVoice[i].env < q->env))
                q = &sDsiVoice[i];
        if (!(v = q))
            return;
    }
    memset(v, 0, sizeof *v);
    wave = d16(off);
    if (type == 1) {
        arc = d16(e + 4 + 2 * d16(off + 2));
        if (!dsi_wave(arc, wave))
            return;
        v->s = sDsiWave[arc][wave].s, v->n = sDsiWave[arc][wave].n, v->loop = sDsiWave[arc][wave].loop;
        v->rate = sDsiWave[arc][wave].rate;
        v->root = sSdat[off + 4];
    } else {  // a tone channel
        if (!noise[0]) {
            u32 r = 1;
            for (i = 0; i < 8 * 8; i++)
                pulse[i / 8][i % 8] = i % 8 >= 7 - i / 8 ? 16000 : -16000;
            for (i = 0; i < 32767; i++)
                r = r * 1103515245 + 12345, noise[i] = r & 0x40000000 ? 12000 : -12000;
        }
        v->s = type == 2 ? pulse[wave & 7] : noise;
        v->n = type == 2 ? 8 : 32767, v->loop = 0, v->rate = 440 * 8, v->root = 69;
    }
    for (i = 0; i < 4; i++)
        adsr[i] = t->env[i] >= 0 ? t->env[i] : sSdat[off + 5 + i];
    v->attack = adsr[0] < 109 ? 255 - adsr[0] : attacks[127 - adsr[0]];
    v->decay = dsi_rate(adsr[1]), v->sustain = (int)(dsi_db(adsr[2]) * 128), v->release = dsi_rate(adsr[3]);
    v->pan = sSdat[off + 9];
    v->key = key, v->velocity = velocity, v->t = t, v->slot = S, v->ticks = length, v->env = -92544, v->last[0] = -1, v->on = 1;
    v->modWait = t->modDelay;
}

static u32 dsi_var(struct DsiTrack *t)
{
    u32 v = 0, b;
    do
        b = sSdat[S->data + t->pc++], v = v << 7 | (b & 127);
    while (b & 128);
    return v;
}

static void dsi_open(struct DsiTrack *t, u32 pc)
{
    memset(t, 0, sizeof *t);
    t->pc = pc, t->used = 1, t->volume = t->expression = t->master = 127, t->pan = 64, t->bendRange = 2, t->noteWait = 1;
    t->modSpeed = 16, t->modRange = 1;
    t->env[0] = t->env[1] = t->env[2] = t->env[3] = -1;
}

static void dsi_step(struct DsiTrack *t)
{
    const u8 *data = sSdat + S->data;
    int limit = 4096;  // a track that never waits is broken: stopped
    while (!t->wait && !t->done) {
        u32 op = data[t->pc++], to;
        if (!--limit || S->data + t->pc + 8 > sSdatSize)
            op = 0xFF;
        if (op < 0x80) {
            int velocity = data[t->pc++], length = dsi_var(t), key = (int)op + t->transpose;
            dsi_note(t, key < 0 ? 0 : key > 127 ? 127 : key, velocity, length);
            if (t->noteWait)
                t->wait = length;
        } else if (op == 0x80)
            t->wait = dsi_var(t);
        else if (op == 0x81)
            t->program = dsi_var(t);
        else if (op == 0x93) {
            int i;
            for (i = 0; i < DSI_TRACKS && S->track[i].used; i++)
                ;
            to = data[t->pc + 1] | data[t->pc + 2] << 8 | data[t->pc + 3] << 16;
            t->pc += 4;
            if (i < DSI_TRACKS)
                dsi_open(&S->track[i], to);
        } else if (op == 0x94 || op == 0x95) {
            to = data[t->pc] | data[t->pc + 1] << 8 | data[t->pc + 2] << 16;
            if (op == 0x95 && t->sp < 4)
                t->stack[t->sp++] = t->pc + 3;
            t->pc = to;
        } else if (op == 0xFD) {
            if (t->sp)
                t->pc = t->stack[--t->sp];
        } else if (op == 0xFE)
            t->pc += 2;
        else if (op == 0xFF)
            t->done = 1;
        else if (op == 0xD4) {
            if (t->nloop < 4)
                t->loopLeft[t->nloop] = data[t->pc], t->loopAt[t->nloop++] = t->pc + 1;
            t->pc++;
        } else if (op == 0xFC) {
            if (t->nloop) {
                if (t->loopLeft[t->nloop - 1] == 1)
                    t->nloop--;
                else {
                    if (t->loopLeft[t->nloop - 1])
                        t->loopLeft[t->nloop - 1]--;
                    t->pc = t->loopAt[t->nloop - 1];
                }
            }
        } else if (op >= 0xB0 && op <= 0xBD)
            t->pc += 3;
        else if (op >= 0xC0 && op <= 0xDF) {
            int v = data[t->pc++], s = (signed char)v;
            switch (op) {
            case 0xC0: t->pan = v; break;
            case 0xC1: t->volume = v; break;
            case 0xC2: t->master = v; break;
            case 0xC3: t->transpose = s; break;
            case 0xC4: t->bend = s; break;
            case 0xC5: t->bendRange = v; break;
            case 0xC7: t->noteWait = v != 0; break;
            case 0xCA: t->modDepth = v; break;
            case 0xCB: t->modSpeed = v; break;
            case 0xCC: t->modType = v; break;
            case 0xCD: t->modRange = v; break;
            case 0xD0: case 0xD1: case 0xD2: case 0xD3: t->env[op - 0xD0] = v; break;
            case 0xD5: t->expression = v; break;
            }
        } else if (op == 0xE0) {
            t->modDelay = data[t->pc] | data[t->pc + 1] << 8;
            t->pc += 2;
        } else if (op == 0xE1) {
            S->tempo = data[t->pc] | data[t->pc + 1] << 8;
            t->pc += 2;
        } else if (op == 0xE3)
            t->pc += 2;
        else
            t->done = 1;
    }
}

static void dsi_start(int song)  // 0 or one without a sequence: silence
{
    u32 e = song ? dsi_song(song) : 0;
    int i;
    for (i = 0; i < DSI_VOICES; i++)
        if (sDsiVoice[i].slot == S)
            sDsiVoice[i].on = 0;
    memset(S->track, 0, sizeof S->track);
    S->song = e ? song : 0;
    if (S == sDsiSlot)
        sStream.on = 0;
    if (!e)
        return;
    if (S == sDsiSlot && song == 408 && sStream.name && dsi_stream_load()) {
        sStream.on = 1, sStream.pos = 0;
        S->tempo = 120, S->counter = 0, S->gain = 1, S->paused = 0;
        return;  // no tracks are opened: only the recording sounds
    }
    S->data = dsi_file(d16(e));
    S->data += d32(S->data + 0x18);
    S->bank = d16(e + 4), S->vol = sSdat[e + 6] ? sSdat[e + 6] : 100;  // 421, 422: 0 in the table, raised by the DSi game
    S->tempo = 120, S->counter = 0, S->gain = 1, S->paused = 0;
    dsi_open(&S->track[0], 0);
}

static void dsi_voice(struct DsiVoice *v, int n)  // add n samples into sDsiBlock
{
    struct DsiTrack *t = v->t;
    double level, pan, semis, step, gain;
    float to[2];
    int i;
    if (v->state == 0) {
        v->env = -((-v->env * v->attack) >> 8);
        if (v->env >= 0)
            v->env = 0, v->state = 1;
    } else if (v->state == 1) {
        v->env -= v->decay;
        if (v->env <= v->sustain)
            v->env = v->sustain, v->state = 2;
    } else if (v->state == 3)
        v->env -= v->release;
    level = (v->slot->gain < 0.001f ? -723 : 200 * log10(v->slot->gain)) + v->env / 128.0 + dsi_db(v->velocity) + dsi_db(t->volume) + dsi_db(t->expression) + dsi_db(t->master) +
            dsi_db(v->slot->vol);
    if (v->state == 3 && level <= -723) {
        v->on = 0;
        return;
    }
    semis = v->key - v->root + t->bend * t->bendRange / 128.0;
    pan = v->pan + t->pan - 64;
    if (t->modDepth) {  // vibrato (or tremolo, auto pan), after its delay
        if (v->modWait > 0)
            v->modWait--;
        else {
            double m = sin(v->modPhase / 32768.0 * 6.283185307) * t->modDepth * t->modRange / 128;
            v->modPhase = (v->modPhase + (t->modSpeed << 6)) & 0x7FFF;
            if (t->modType == 0)
                semis += m;
            else if (t->modType == 1)
                level += m * 60;
            else
                pan += m * 64;
        }
    }
    gain = pow(10, level / 200);
    pan = pan < 0 ? 0 : pan > 127 ? 1 : pan / 127;
    to[0] = gain * (pan < 0.5 ? 1 : 2 * (1 - pan));
    to[1] = gain * (pan > 0.5 ? 1 : 2 * pan);
    if (v->last[0] < 0)
        v->last[0] = to[0], v->last[1] = to[1];
    step = v->rate * pow(2, semis / 12) / 48000;
    for (i = 0; i < n; i++, v->pos += step) {
        float x, ramp = (i + 1.0f) / n;
        if (v->pos >= v->n) {
            if (v->loop < 0) {
                v->on = 0;
                break;
            }
            v->pos = v->loop + fmod(v->pos - v->loop, v->n - v->loop);
        }
        x = v->s[(int)v->pos];  // no interpolation, as the DS sound hardware plays samples
        sDsiBlock[i][0] += x * (v->last[0] + (to[0] - v->last[0]) * ramp);
        sDsiBlock[i][1] += x * (v->last[1] + (to[1] - v->last[1]) * ramp);
    }
    v->last[0] = to[0], v->last[1] = to[1];
}

static void dsi_stop_all(void)
{
    for (S = sDsiSlot; S < sDsiSlot + DSI_SLOTS; S++)
        dsi_start(0), S->header = 0, S->mp = 0;
    sDsiLen = sDsiRead = 0;
}

// the next output sample (48 kHz), added to *left and *right in 16-bit units
static void dsi_next(float *left, float *right)
{
    static const float level = 0.7f;  // near the GBA mix's music (walkthrough step 96)
    if (sDsiRead == sDsiLen) {  // the next player period
        int i;
        double end = sDsiPos + DSI_TICK * 48000;
        sDsiLen = (int)end, sDsiRead = 0, sDsiPos = end - (int)end;
        memset(sDsiBlock, 0, sizeof sDsiBlock);
        for (S = sDsiSlot; S < sDsiSlot + DSI_SLOTS; S++) {
            if (!S->song || S->paused)
                continue;
            while (S->counter >= 240) {
                S->counter -= 240;
                for (i = 0; i < DSI_VOICES; i++)
                    if (sDsiVoice[i].on && sDsiVoice[i].slot == S && sDsiVoice[i].ticks > 0 && !--sDsiVoice[i].ticks)
                        sDsiVoice[i].state = 3;
                for (i = 0; i < DSI_TRACKS; i++) {
                    struct DsiTrack *t = &S->track[i];
                    if (!t->used)
                        continue;
                    if (t->wait)
                        t->wait--;
                    if (!t->wait)
                        dsi_step(t);
                }
            }
            S->counter += S->tempo;
        }
        for (i = 0; i < DSI_VOICES; i++)
            if (sDsiVoice[i].on && !sDsiVoice[i].slot->paused)
                dsi_voice(&sDsiVoice[i], sDsiLen);
        if (sStream.on && !sDsiSlot[0].paused) {
            float gain = sStream.vol / 127.0f * sDsiSlot[0].gain;
            for (i = 0; i < sDsiLen; i++, sStream.pos += sStream.rate / 48000.0) {
                float x;
                if (sStream.pos >= sStream.end)
                    sStream.pos -= sStream.end - sStream.loop;
                x = sStream.s[(u32)sStream.pos] * gain;
                sDsiBlock[i][0] += x, sDsiBlock[i][1] += x;
            }
        }
    }
    *left += sDsiBlock[sDsiRead][0] * level;
    *right += sDsiBlock[sDsiRead][1] * level;
    sDsiRead++;
}

// ---- following the game's music players ----

static void dsi_follow(void)  // once a frame, with player 1's memory in place
{
    static const u8 players[DSI_SLOTS] = { 1, 2, 30, 31 };
    int k;
    if (sStreamForced && R8(0x03006D10) == 5) {  // back at the stage select
        dsi_stream_unforce();
        return;
    }
    for (k = 0; k < DSI_SLOTS; k++) {
        u32 mp, head, status, now, n, song = 0;
        S = &sDsiSlot[k];
        mp = R32(0x083C3A3C + 12 * players[k]), head = R32(mp), status = R32(mp + 4), now = R32(mp + 12);
        if (head != S->header || (head && (now < S->clock || (!S->song && (status & 0xFFFF) && !(status >> 31))))) {
            // another song, the same one again, or switched on while it plays (from its start)
            for (n = 400; n <= 441; n++)
                if (R32(0x083C3BBC + 8 * n) == head)
                    song = n;
            S->header = head;
            dsi_start(status >> 31 && !(status & 0xFFFF) ? 0 : song);
            S->gbaTempo = 0x100;
        }
        S->clock = now;
        S->mp = S->song ? mp : 0;
        if (!S->song)
            continue;
        S->tracks = R32(mp + 0x2C), S->tracksEnd = S->tracks + R8(mp + 8) * 0x50;
        S->paused = status >> 31;
        if (!(status & 0xFFFF) && !(status >> 31)) {  // every track ended or the song was stopped
            dsi_start(0), S->mp = 0;
            continue;
        }
        S->gain = R16(mp + 0x24) ? R16(mp + 0x28) / 256.0f : 1;  // fading out
        if (R16(mp + 0x1E) && R16(mp + 0x1E) != S->gbaTempo) {  // the game's tempo change, relative
            S->tempo = S->tempo * R16(mp + 0x1E) / S->gbaTempo;
            S->gbaTempo = R16(mp + 0x1E);
        }
    }
}

// is the GBA channel at address ch (struct SoundChannel or CgbChannel: track at +0x2C) playing a replaced song?
static int dsi_owns(u32 ch)
{
    u32 t = R32(ch + 0x2C);
    int k;
    for (k = 0; sDsi && k < DSI_SLOTS; k++)
        if (sDsiSlot[k].mp && t >= sDsiSlot[k].tracks && t < sDsiSlot[k].tracksEnd)
            return 1;
    return 0;
}
