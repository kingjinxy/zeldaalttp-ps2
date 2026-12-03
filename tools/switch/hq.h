// The optional high-quality mix (--hq), alongside the game's own mixer, which still runs and keeps the notes' state.
// Each frame, for each channel, the same stretch of its wave the game's mixer is about to play is rendered again at
// 48 kHz in floating point: cubic interpolation instead of linear to 10.5 kHz, volume changes spread over the frame
// instead of stepped, no 8-bit wrap or rounding, the same reverb at full precision. It starts from the game's state
// every frame, so it can't drift. Included by mixer.h.
#define HQ_MAX 820
#define HQ_RING 16

static int sHQ;
static float sHqRing[HQ_RING][2][HQ_MAX];  // the last frames' sampled mix (right, left), for the reverb
static float sHqVol[16][2];                // each channel's volume last frame
static int sHqAt, sHqCount;                // this frame's place in the ring and its length

static void hq_begin(u32 info)
{
    static u32 owed;
    u32 reverb = R8(info + 5), period = R8(info + 11);
    int i, prev, next;
    owed += 280896u * (48000 / 64);
    sHqCount = owed / (16777216u / 64);
    owed %= 16777216u / 64;
    sHqAt = (sHqAt + 1) % HQ_RING;
    if (period < 2 || period >= HQ_RING)
        period = 2;
    prev = (sHqAt + HQ_RING - period) % HQ_RING, next = (sHqAt + HQ_RING - period + 1) % HQ_RING;
    for (i = 0; i < sHqCount; i++) {  // as sound_mix: the block's own old samples and the next block's, both channels
        float v = (sHqRing[prev][0][i] + sHqRing[prev][1][i] + sHqRing[next][0][i] + sHqRing[next][1][i]) * reverb / 512;
        sHqRing[sHqAt][0][i] = sHqRing[sHqAt][1][i] = v;
    }
}

// the wave's sample k places on from the loop-unrolled position (count: samples left before the end)
static float hq_at(u32 ptr, int k, int count, u32 loopPtr, u32 loopLen)
{
    if (k >= count) {
        if (!loopLen)
            return 0;
        return (signed char)R8(loopPtr + (k - count) % loopLen);
    }
    return (signed char)R8(ptr + k);
}

// channel c, about to be mixed: its volumes, position (ptr and a 23-bit fraction), samples left, advance per sample of
// the game's mix (23-bit fraction) and how many of those this frame has
static void hq_channel(int c, int isNew, int volR, int volL, u32 ptr, u32 frac, int count, double step, u32 loopPtr,
                       u32 loopLen, u32 n)
{
    double pos = frac / 8388608.0, add = step * n / sHqCount;
    float fromR = isNew ? 0 : sHqVol[c][0], fromL = isNew ? 0 : sHqVol[c][1];
    int i;
    for (i = 0; i < sHqCount; i++, pos += add) {
        int k = (int)pos;
        float t = pos - k, a, b, d, e, s, ramp = (i + 1.0f) / sHqCount;
        if (!loopLen && k >= count)
            break;
        a = k ? hq_at(ptr, k - 1, count, loopPtr, loopLen) : hq_at(ptr, 0, count, loopPtr, loopLen);
        b = hq_at(ptr, k, count, loopPtr, loopLen);
        d = hq_at(ptr, k + 1, count, loopPtr, loopLen);
        e = hq_at(ptr, k + 2, count, loopPtr, loopLen);
        s = b + 0.5f * t * (d - a + t * (2 * a - 5 * b + 4 * d - e + t * (3 * (b - d) + e - a)));  // Catmull-Rom
        sHqRing[sHqAt][0][i] += s * (fromR + (volR - fromR) * ramp) / 256;
        sHqRing[sHqAt][1][i] += s * (fromL + (volL - fromL) * ramp) / 256;
    }
    sHqVol[c][0] = volR, sHqVol[c][1] = volL;
}
