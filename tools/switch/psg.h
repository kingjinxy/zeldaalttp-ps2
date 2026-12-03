// The GBA's four tone and noise channels (the Game Boy's): two square waves (the first with a frequency sweep), a
// 4-bit wave table and a noise generator, driven by the register writes of the m4a driver (CgbSound) and generated at
// the output rate. Included by mixer.h; player 1's registers only.
// shortcut: each output sample is the channel's level at that instant (no band limiting), so high notes alias; filter or
// oversample if that's audible. Register behaviour covered: what the driver uses (trigger, envelope, length, sweep, wave
// banks); the hardware's quirks aren't.
#define RATE 48000  // --wav's rate
static u32 sHwRate = 32768;  // the chip's output rate (SOUNDBIAS), at which the channels are generated
static u32 sMute;            // --mute: bits 0-3 the tone and noise channels, 4 and 5 sampled channels A and B
static u32 sCgbMute;         // tone channels playing a song the DSi player replaces (dsi.h)

static struct {
    int on, vol, envTimer, length;
    u32 phase;  // square: 1/8ths of a period; wave: samples; both with 16 fraction bits
    u16 lfsr;
} sPsg[4];
static int sSweepTimer, sFrameClock, sSweepFreq;
static u8 sWave[2][16];

static u16 reg(u32 o) { return IO16(o); }

static void psg_write(u32 o, u32 size)  // after the game stored size bytes at I/O offset o
{
    static const u32 env[4] = { 0x62, 0x68, 0, 0x78 }, freq[4] = { 0x64, 0x6C, 0x74, 0x7C }, len[4] = { 0x62, 0x68, 0x72, 0x78 };
    u32 end = o + size;
    int c;
    if (o < 0xA0 && end > 0x90) {  // wave RAM: writes go to the bank not playing
        u32 a;
        for (a = o < 0x90 ? 0x90 : o; a < end && a < 0xA0; a++)
            sWave[!(reg(0x70) >> 6 & 1)][a - 0x90] = io[a];
    }
    for (c = 0; c < 4; c++) {
        if (o <= len[c] && end > len[c])
            sPsg[c].length = c == 2 ? 256 - (reg(len[c]) & 0xFF) : 64 - (reg(len[c]) & 0x3F);
        if (c != 2 && o <= env[c] + 1 && end > env[c] + 1 && !(reg(env[c]) & 0xF800))
            sPsg[c].on = 0;  // volume 0, falling: the channel's output is off
        if (o <= freq[c] + 1 && end > freq[c] + 1 && (reg(freq[c]) & 0x8000)) {  // trigger
            sPsg[c].on = c == 2 ? reg(0x70) >> 7 & 1 : (reg(env[c]) & 0xF800) != 0;
            if (c != 2)
                sPsg[c].vol = reg(env[c]) >> 12, sPsg[c].envTimer = reg(env[c]) >> 8 & 7;
            if (!sPsg[c].length)
                sPsg[c].length = c == 2 ? 256 : 64;
            if (c == 2)
                sPsg[c].phase = 0;
            if (c == 3)
                sPsg[c].lfsr = 0x7FFF;
            if (c == 0)
                sSweepFreq = reg(0x64) & 0x7FF, sSweepTimer = reg(0x60) >> 4 & 7;
        }
    }
}

static void psg_clock(void)  // 512 Hz: length at 256 Hz, sweep at 128 Hz, envelope at 64 Hz
{
    int c, step = sFrameClock++ & 7;
    if (!(step & 1))
        for (c = 0; c < 4; c++)
            if (reg(c == 0 ? 0x64 : c == 1 ? 0x6C : c == 2 ? 0x74 : 0x7C) & 0x4000 && sPsg[c].length && !--sPsg[c].length)
                sPsg[c].on = 0;
    if ((step & 3) == 2 && (reg(0x60) & 0x70) && --sSweepTimer <= 0) {
        int d = sSweepFreq >> (reg(0x60) & 7);
        sSweepTimer = reg(0x60) >> 4 & 7;
        if (reg(0x60) & 7) {
            int f = (reg(0x60) & 8) ? sSweepFreq - d : sSweepFreq + d;
            if (f > 2047)
                sPsg[0].on = 0;
            else
                sSweepFreq = f;
        }
    }
    if (step == 7)
        for (c = 0; c < 4; c++) {
            u32 e = reg(c == 0 ? 0x62 : c == 1 ? 0x68 : 0x78);
            if (c == 2 || !(e & 0x700) || --sPsg[c].envTimer > 0)
                continue;
            sPsg[c].envTimer = e >> 8 & 7;
            if ((e & 0x800) && sPsg[c].vol < 15)
                sPsg[c].vol++;
            else if (!(e & 0x800) && sPsg[c].vol > 0)
                sPsg[c].vol--;
        }
}

// one sample at sHwRate, added to *left and *right in the chip's units: a sampled channel at full volume is s8 * 4
// (swings 1024), a tone channel at full volume swings 240 (mGBA's gb/audio.c and gba/audio.c)
static void psg_sample(int *left, int *right)
{
    static u32 clock;
    static const u8 duty[4] = { 0x01, 0x81, 0x87, 0x7E };
    int c, v[4] = { 0 }, l = 0, r = 0, cntL = reg(0x80), ratio = reg(0x82) & 3;
    if (!(reg(0x84) & 0x80))
        return;
    for (clock += 512; clock >= sHwRate; clock -= sHwRate)
        psg_clock();
    for (c = 0; c < 2; c++) {
        u32 f = c ? reg(0x6C) & 0x7FF : (reg(0x60) & 0x70) ? (u32)sSweepFreq : reg(0x64) & 0x7FF;
        sPsg[c].phase += (u32)((131072ull * 8 << 16) / ((2048 - f) * sHwRate));
        if (sPsg[c].on)
            v[c] = (duty[reg(c ? 0x68 : 0x62) >> 6 & 3] >> (sPsg[c].phase >> 16 & 7) & 1) ? sPsg[c].vol : -sPsg[c].vol;
    }
    if (sPsg[2].on && (reg(0x70) & 0x80)) {
        u32 pos, nib, cnt = reg(0x72);
        sPsg[2].phase += (u32)((2097152ull << 16) / ((2048 - (reg(0x74) & 0x7FF)) * sHwRate));
        pos = (sPsg[2].phase >> 16) & ((reg(0x70) & 0x20) ? 63 : 31);
        nib = sWave[(reg(0x70) >> 6 ^ pos >> 5) & 1][(pos & 31) / 2];
        nib = pos & 1 ? nib & 15 : nib >> 4;
        v[2] = ((int)nib * 2 - 15) * ((cnt & 0x8000) ? 3 : (cnt >> 13 & 3) == 1 ? 4 : (cnt >> 13 & 3) == 2 ? 2 : (cnt >> 13 & 3) == 3) / 4;
    }
    if (sPsg[3].on) {
        u32 n = reg(0x7C), div = n & 7, hz = (div ? 524288 / div : 1048576) >> ((n >> 4 & 15) + 1);
        static u32 acc;
        for (acc += hz; acc >= sHwRate; acc -= sHwRate) {
            u32 bit = (sPsg[3].lfsr ^ sPsg[3].lfsr >> 1) & 1;
            sPsg[3].lfsr = sPsg[3].lfsr >> 1 | bit << 14;
            if (n & 8)
                sPsg[3].lfsr = (sPsg[3].lfsr & ~0x40) | bit << 6;
        }
        v[3] = (sPsg[3].lfsr & 1) ? -sPsg[3].vol : sPsg[3].vol;
    }
    for (c = 0; c < 4; c++) {
        if ((sMute | sCgbMute) >> c & 1)
            v[c] = 0;
        if (cntL >> (8 + c) & 1)
            r += v[c];
        if (cntL >> (12 + c) & 1)
            l += v[c];
    }
    // 15 -> +-120, times the master volume (1-8 of 8) and the 25/50/100 % setting
    *right += r * 8 * ((cntL & 7) + 1) / 8 >> (ratio == 0 ? 2 : ratio == 1 ? 1 : 0);
    *left += l * 8 * ((cntL >> 4 & 7) + 1) / 8 >> (ratio == 0 ? 2 : ratio == 1 ? 1 : 0);
}
