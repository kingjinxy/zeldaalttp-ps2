// The m4a driver's mixer in C (SoundMainRAM, ARM code at ROM 0x08133A58 run from IWRAM 0x03006D18; included by boot.c).
// Entered from SoundMain (sub_081339D4) with r0 = SoundInfo, r4 = its DMA counter, r5 = this frame's place in the
// buffer, r8 = samples per frame and SoundMain's frame on the stack, which the mixer returns from. The buffer: right
// channel at SoundInfo + 0x350, left 0x630 above it, signed 8-bit.
// shortcut: SoundInfo.maxLines (give up when the frame's time is used) is ignored; add it if mGBA ever drops channels.
#define LEFT 0x630

#ifdef MIXER_ONLY  // the replay checker (rt.c): no output
#define mix_out(buf, info, n) ((void)0)
#else
#include "psg.h"

static FILE *sWav;
static u32 sWavSamples;

// This frame's sound at 48 kHz to --wav, 16-bit stereo: the mixed samples, each held until the next as the hardware
// does, plus the tone and noise channels
static void mix_out(u32 buf, u32 info, u32 n)
{
    static u32 acc;  // output samples owed: the frame lasts 280896 / 16777216 s
    u32 i, count;
    (void)info;
    if (!sWav || G != sGba)
        return;
    acc += 280896u * (RATE / 16);
    count = acc / (16777216u / 16);
    acc %= 16777216u / 16;
    for (i = 0; i < count; i++) {
        u32 k = i * n / count;
        int r = (signed char)R8(buf + k) * 256, l = (signed char)R8(buf + LEFT + k) * 256;
        short s[2];
        psg_sample(&l, &r);
        s[0] = l > 32767 ? 32767 : l < -32768 ? -32768 : l;
        s[1] = r > 32767 ? 32767 : r < -32768 ? -32768 : r;
        fwrite(s, 4, 1, sWav);
    }
    sWavSamples += count;
}
#endif

static void mix_channel(u32 info, u32 ch, u32 buf, u32 n)
{
    u32 status = R8(ch), wav = R32(ch + 0x24), env, v, i, ptr, loopPtr = 0, loopLen = 0;
    s32 count;
    int volR, volL;
    if (!(status & 0xC7))
        return;
    if (status & 0x80) {  // a new note
        if (status & 0x40) {
            W8(ch, 0);
            return;
        }
        status = 3;
        W32(ch + 0x28, wav + 16);
        W32(ch + 0x18, R32(wav + 12));
        env = 0;
        W32(ch + 0x1C, 0);
        if (R8(wav + 3) & 0xC0)
            status |= 0x10;  // loops
        W8(ch, status);
        goto attack;
    }
    env = R8(ch + 9);
    if (status & 4) {  // pseudo echo: a number of frames at the echo volume
        u32 left = R8(ch + 13);
        W8(ch + 13, left - 1);
        if (left <= 1)
            goto off;
    } else if (status & 0x40) {  // released
        env = env * R8(ch + 7) >> 8;
        if (env <= R8(ch + 12))
            goto echo;
    } else if ((status & 3) == 2) {  // decay
        env = env * R8(ch + 5) >> 8;
        if (env <= R8(ch + 6)) {
            env = R8(ch + 6);
            if (!env)
                goto echo;
            W8(ch, --status);
        }
    } else if ((status & 3) == 3) {
    attack:
        env += R8(ch + 4);
        if (env >= 255) {
            env = 255;
            W8(ch, --status);
        }
    }
    goto apply;
echo:
    env = R8(ch + 12);
    if (!env)
        goto off;
    status |= 4;
    W8(ch, status);
apply:
    W8(ch + 9, env);
    v = (R8(info + 7) + 1) * env >> 4;  // master volume
    volR = R8(ch + 2) * v >> 8, volL = R8(ch + 3) * v >> 8;
    W8(ch + 10, volR);
    W8(ch + 11, volL);
    volR &= 0xFF, volL &= 0xFF;
    if (status & 0x10) {
        u32 start = R32(wav + 8);
        loopPtr = wav + 16 + start;
        loopLen = R32(wav + 12) - start;
    }
    count = R32(ch + 0x18);
    ptr = R32(ch + 0x28);
#define ADD(s) (W8(buf + i, R8(buf + i) + ((volR * (s)) >> 8)), W8(buf + LEFT + i, R8(buf + LEFT + i) + ((volL * (s)) >> 8)))
    if (R8(ch + 1) & 8) {  // fixed rate: one sample of the wave per output sample
        for (i = 0; i < n; i++) {
            int s = (signed char)R8(ptr);
            ptr++;
            ADD(s);
            if (--count == 0) {
                if (!loopLen)
                    goto off;
                count = loopLen, ptr = loopPtr;
            }
        }
    } else {  // resampled with linear interpolation; the position's fraction has 23 bits
        u32 frac = R32(ch + 0x1C), step = R32(info + 0x18) * R32(ch + 0x20);
        int s0 = (signed char)R8(ptr), delta;
        ptr++;
        delta = (signed char)R8(ptr) - s0;
        for (i = 0; i < n; i++) {
            int s = s0 + ((s32)(frac * (u32)delta) >> 23);
            u32 adv;
            ADD(s);
            frac += step;
            adv = frac >> 23;
            if (!adv)
                continue;
            frac &= ~0x3F800000u;
            count -= adv;
            if (count <= 0) {
                u32 skip;
                if (!loopLen)
                    goto off;
                skip = -count;
                for (count += loopLen; count <= 0; count += loopLen)
                    skip -= loopLen;
                ptr = loopPtr + skip;
                s0 = (signed char)R8(ptr);
            } else if (adv == 1)
                s0 += delta;
            else {
                ptr += adv - 1;
                s0 = (signed char)R8(ptr);
            }
            ptr++;
            delta = (signed char)R8(ptr) - s0;
        }
        ptr--;
        W32(ch + 0x1C, frac);
    }
#undef ADD
    W32(ch + 0x18, count);
    W32(ch + 0x28, ptr);
    return;
off:
    W8(ch, 0);
}

static void sound_mix(void)
{
    u32 info = gCpu.r[0], buf = gCpu.r[5], n = gCpu.r[8], reverb = R8(info + 5), sp, i;
    if (reverb) {  // echo of what's already in the buffer: this frame's old samples and the next frame's
        u32 next = gCpu.r[4] == 2 ? info + 0x350 : buf + n;
        for (i = 0; i < n; i++) {
            int sum = (signed char)R8(buf + LEFT + i) + (signed char)R8(buf + i) + (signed char)R8(next + LEFT + i) +
                      (signed char)R8(next + i);
            int out = (int)(sum * reverb) >> 9;
            if (out & 0x80)
                out++;
            W8(buf + LEFT + i, out);
            W8(buf + i, out);
        }
    } else {
        for (i = 0; i < n; i++) {
            W8(buf + i, 0);
            W8(buf + LEFT + i, 0);
        }
    }
    for (i = 0; i < R8(info + 6); i++)
        mix_channel(info, info + 0x50 + 0x40 * i, buf, n);
    mix_out(buf, info, n);
    // SoundMain's exit: unlock, its stack frame, back to its caller
    W32(info, 0x68736D53);
    sp = gCpu.r[13] + 28;
    for (i = 0; i < 4; i++)
        gCpu.r[8 + i] = R32(sp + 4 * i);
    for (i = 0; i < 4; i++)
        gCpu.r[4 + i] = R32(sp + 16 + 4 * i);
    gCpu.r[15] = R32(sp + 32);
    gCpu.r[13] = sp + 36;
}
