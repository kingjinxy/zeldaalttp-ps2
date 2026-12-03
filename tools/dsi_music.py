#!/usr/bin/env python3
"""Prototype: renders the DSi Anniversary Edition's sequenced music (the user's own ROM, reference/dsi/fsae.app) to a
WAV, to judge it before building a player into the port. Nothing read from the ROM is ever committed.

    python3 tools/dsi_music.py ROM OUT.wav SONG:SECONDS ...        # SONG: 400-441, the GBA's song numbers
    python3 tools/dsi_music.py ROM --info

The DS sound formats: SDAT holds sequences (SSEQ), instrument banks (SBNK) and wave archives (SWAR). The player
advances every 64*2728 bus cycles (5.2 ms), 48 ticks a quarter note, envelopes in tenths of a decibel.
shortcut: no modulation (vibrato), portamento, sweep, variables or random commands (counted and reported); no reverb
(the DSi game may add effects in code). Add what --info and the report show the songs use.
"""
import collections, struct, sys
import numpy as np

RATE = 48000
FRAME = 64 * 2728 / 33513982
ATTACK_TABLE = [0, 1, 5, 14, 26, 38, 51, 63, 73, 84, 92, 100, 109, 116, 123, 127, 132, 137, 143]
IMA_STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
             107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
             876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
             4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
             22385, 24623, 27086, 29794, 32767]


def u16(d, o):
    return struct.unpack_from("<H", d, o)[0]


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


class Sdat:
    def __init__(self, rom):
        i = rom.find(b"SDAT\xff\xfe\x00\x01")
        if i < 0:
            sys.exit("no SDAT in the ROM")
        self.d = d = rom[i:i + u32(rom, i + 8)]
        symb, info, fat = u32(d, 0x10), u32(d, 0x18), u32(d, 0x20)
        self.files = [(u32(d, fat + 12 + 16 * k), u32(d, fat + 16 + 16 * k)) for k in range(u32(d, fat + 8))]

        def table(i):
            t = info + u32(d, info + 8 + 4 * i)
            return [info + o if (o := u32(d, t + 4 + 4 * k)) else None for k in range(u32(d, t))]

        names = symb + u32(d, symb + 8)
        self.songs = {}
        for k, e in enumerate(table(0)):
            o = u32(d, names + 4 + 4 * k)
            if e and o:
                name = d[symb + o:d.index(0, symb + o)].decode()
                self.songs[int(name.rsplit("SND", 1)[1])] = (u16(d, e), u16(d, e + 4), d[e + 6])
        self.banks, self.arcs, self.waves = table(2), table(3), {}

    def file(self, i):
        o, n = self.files[i]
        return self.d[o:o + n]

    def wave(self, arc, i):
        if (arc, i) not in self.waves:
            a = self.file(u16(self.d, self.arcs[arc]))
            p = u32(a, 0x3C + 4 * i)
            kind, loops, rate = a[p], a[p + 1], u16(a, p + 2)
            start, length = u16(a, p + 6) * 4, u32(a, p + 8) * 4
            raw = a[p + 12:p + 12 + start + length]
            if kind == 0:
                s = np.frombuffer(raw, np.int8).astype(np.float64) * 256
                loop = start
            elif kind == 1:
                s = np.frombuffer(raw[:len(raw) & ~1], np.int16).astype(np.float64)
                loop = start // 2
            else:
                pred, index = struct.unpack_from("<hB", raw, 0)
                out = []
                for byte in raw[4:]:
                    for nib in (byte & 15, byte >> 4):
                        step = IMA_STEPS[index]
                        diff = step >> 3
                        diff += step if nib & 4 else 0
                        diff += step >> 1 if nib & 2 else 0
                        diff += step >> 2 if nib & 1 else 0
                        pred = max(-32767, pred - diff) if nib & 8 else min(32767, pred + diff)
                        index = min(88, max(0, index + (-1, -1, -1, -1, 2, 4, 6, 8)[nib & 7]))
                        out.append(pred)
                s = np.array(out, np.float64)
                loop = (start - 4) * 2
            self.waves[arc, i] = (s, rate, loop if loops else None)
        return self.waves[arc, i]

    def instrument(self, bank, program, key):
        """-> (type, wave, arc, root, attack, decay, sustain, release, pan) or None"""
        e = self.banks[bank]
        b = self.file(u16(self.d, e))
        arcs = [u16(self.d, e + 4 + 2 * k) for k in range(4)]
        if program >= u32(b, 0x38):
            return None
        kind, off = b[0x3C + 4 * program], u16(b, 0x3D + 4 * program)
        if kind == 16:  # a drum set: one entry per key
            lo, hi = b[off], b[off + 1]
            if not lo <= key <= hi:
                return None
            p = off + 2 + 12 * (key - lo)
            kind, off = u16(b, p), p + 2
        elif kind == 17:  # key split
            for r in range(8):
                if key <= b[off + r]:
                    break
            p = off + 8 + 12 * r
            kind, off = u16(b, p), p + 2
        if kind not in (1, 2, 3):
            return None
        wave, arc = u16(b, off), u16(b, off + 2)
        return (kind, wave, arcs[arc] if kind == 1 else None) + tuple(b[off + 4:off + 10])


def db(x):  # a 0-127 volume in tenths of a decibel (square law)
    return -723 if x <= 0 else max(-723, 400 * np.log10(min(x, 127) / 127))


def rate_of(r):  # decay and release speeds, in 1/128 tenth-dB per frame
    return 0xFFFF if r == 127 else 0x3C00 if r == 126 else 2 * r + 1 if r < 50 else 0x1E00 // (126 - r)


class Voice:
    def __init__(self, sdat, ins, key, velocity, track, ticks):
        self.kind, wave, arc, self.root, a, d, s, r, self.pan = ins
        self.attack = 255 - a if a < 109 else ATTACK_TABLE[127 - a]
        self.decay, self.sustain, self.release = rate_of(d), db(s) * 128, rate_of(r)
        if self.kind == 1:
            self.s, self.rate, self.loop = sdat.wave(arc, wave)
        else:  # a tone channel: one period of a pulse (duty (wave + 1) / 8) or noise
            self.root = 69
            if self.kind == 2:
                self.s = np.where(np.arange(8) >= 7 - (wave & 7), 16000.0, -16000.0)
                self.rate, self.loop = 440 * 8, 0
            else:
                self.s = np.random.default_rng(1).choice((-12000.0, 12000.0), 32767)
                self.rate, self.loop = 440 * 8, 0
        self.key, self.velocity, self.track, self.ticks = key, velocity, track, ticks
        self.env, self.state, self.pos, self.last = -92544.0, 0, 0.0, None

    def frame(self, out, n):
        """add n samples into out (n, 2); False when the voice is over"""
        if self.state == 0:
            self.env = -((-int(self.env) * self.attack) >> 8)
            if self.env >= 0:
                self.env, self.state = 0, 1
        elif self.state == 1:
            self.env -= self.decay
            if self.env <= self.sustain:
                self.env, self.state = self.sustain, 2
        elif self.state == 3:
            self.env -= self.release
        t = self.track
        level = self.env / 128 + db(self.velocity) + db(t.volume) + db(t.expression) + db(t.master) + db(t.seqvol)
        if self.state == 3 and level <= -723:
            return False
        gain = 10 ** (level / 200)
        pan = min(127, max(0, self.pan + t.pan - 64)) / 127
        gains = np.array([gain * min(1.0, 2 * (1 - pan)), gain * min(1.0, 2 * pan)])
        step = self.rate * 2 ** ((self.key - self.root + t.bend * t.bendrange / 128) / 12) / RATE
        at = self.pos + step * np.arange(n)
        self.pos += step * n
        size = len(self.s)
        alive = True
        if self.loop is not None:
            span = size - self.loop
            at = np.where(at >= size, self.loop + np.mod(at - self.loop, span), at)
            if self.pos >= size:
                self.pos = self.loop + (self.pos - self.loop) % span
        else:
            alive = self.pos < size
        i = at.astype(np.int64)
        f = at - i

        def get(j):
            if self.loop is not None:
                j = np.where(j >= size, j - (size - self.loop), j)
            return np.where((j >= 0) & (j < size), self.s[np.clip(j, 0, size - 1)], 0.0)

        a, b, c, e = get(i - 1), get(i), get(i + 1), get(i + 2)  # Catmull-Rom
        v = b + 0.5 * f * (c - a + f * (2 * a - 5 * b + 4 * c - e + f * (3 * (b - c) + e - a)))
        prev = gains if self.last is None else self.last
        ramp = (np.arange(1, n + 1) / n)[:, None]
        out += v[:, None] * (prev + (gains - prev) * ramp)
        self.last = gains
        return alive


class Track:
    def __init__(self, pc, seqvol):
        self.pc, self.wait, self.program, self.done = pc, 0, 0, False
        self.volume = self.expression = self.master = 127
        self.seqvol, self.pan, self.bend, self.bendrange, self.transpose = seqvol, 64, 0, 2, 0
        self.notewait, self.stack, self.loops = True, [], []
        self.env = {}


def render(sdat, song, seconds, used, missed):
    file, bank, seqvol = sdat.songs[song]
    d = sdat.file(file)
    data = d[u32(d, 0x18):]
    tracks = [Track(0, seqvol)]
    tempo, counter, voices = 120, 0, []
    frames = int(seconds / FRAME)
    out = np.zeros((int(frames * FRAME * RATE) + RATE, 2))
    pos = 0.0

    def var(t):
        v = 0
        while True:
            b = data[t.pc]
            t.pc += 1
            v = v << 7 | (b & 127)
            if not b & 128:
                return v

    def step(t):
        nonlocal tempo
        while not t.wait and not t.done:
            op = data[t.pc]
            t.pc += 1
            used[op if op >= 0x80 else "note"] += 1
            if op < 0x80:
                velocity = data[t.pc]
                t.pc += 1
                length = var(t)
                key = min(127, max(0, op + t.transpose))
                ins = sdat.instrument(bank, t.program, key)
                if ins:
                    ins = list(ins)
                    for k, v in t.env.items():
                        ins[k] = v
                    voices.append(Voice(sdat, ins, key, velocity, t, length))
                else:
                    missed[bank, t.program] += 1
                if t.notewait:
                    t.wait = length
            elif op == 0x80:
                t.wait = var(t)
            elif op == 0x81:
                t.program = var(t)
            elif op == 0x93:
                tracks.append(Track(int.from_bytes(data[t.pc + 1:t.pc + 4], "little"), seqvol))
                t.pc += 4
            elif op in (0x94, 0x95):
                to = int.from_bytes(data[t.pc:t.pc + 3], "little")
                if op == 0x95:
                    t.stack.append(t.pc + 3)
                t.pc = to
            elif op == 0xFD:
                t.pc = t.stack.pop()
            elif op == 0xFE:
                t.pc += 2
            elif op == 0xFF:
                t.done = True
            elif op == 0xD4:
                t.loops.append([t.pc + 1, data[t.pc]])
                t.pc += 1
            elif op == 0xFC:
                if t.loops:
                    start, count = t.loops[-1]
                    if count == 1:
                        t.loops.pop()
                    else:
                        t.loops[-1][1] = max(0, count - 1)
                        t.pc = start
            elif 0xB0 <= op <= 0xBD:
                t.pc += 3
            elif 0xC0 <= op <= 0xDF:
                v = data[t.pc]
                t.pc += 1
                s = v - 256 if v > 127 else v
                if op == 0xC0:
                    t.pan = v
                elif op == 0xC1:
                    t.volume = v
                elif op == 0xC2:
                    t.master = v
                elif op == 0xC3:
                    t.transpose = s
                elif op == 0xC4:
                    t.bend = s
                elif op == 0xC5:
                    t.bendrange = v
                elif op == 0xC7:
                    t.notewait = bool(v)
                elif op == 0xD5:
                    t.expression = v
                elif 0xD0 <= op <= 0xD3:  # the instrument's attack, decay, sustain, release replaced
                    t.env[4 + op - 0xD0] = v
            elif op == 0xE1:
                tempo = u16(data, t.pc)
                t.pc += 2
            elif op in (0xE0, 0xE3):
                t.pc += 2
            else:
                sys.exit("song %d: command %02X not handled" % (song, op))

    for _ in range(frames):
        while counter >= 240:
            counter -= 240
            for v in voices:
                if v.ticks > 0:
                    v.ticks -= 1
                    if not v.ticks:
                        v.state = 3
            for t in list(tracks):
                if t.wait:
                    t.wait -= 1
                if not t.wait:
                    step(t)
        counter += tempo
        n = int(pos + FRAME * RATE) - int(pos)
        block = out[int(pos):int(pos) + n]
        voices[:] = [v for v in voices if v.frame(block, n)]
        pos += FRAME * RATE
    return out[:int(seconds * RATE)]


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    sdat = Sdat(open(sys.argv[1], "rb").read())
    used, missed = collections.Counter(), collections.Counter()
    if sys.argv[2] == "--info":
        print("songs", min(sdat.songs), "-", max(sdat.songs), len(sdat.songs))
        return
    parts = []
    for a in sys.argv[3:]:
        song, seconds = a.split(":")
        parts.append(render(sdat, int(song), float(seconds), used, missed))
    out = np.concatenate(parts)
    out *= 0.9 * 32767 / max(1.0, np.abs(out).max())
    pcm = out.astype(np.int16).tobytes()
    with open(sys.argv[2], "wb") as f:
        f.write(struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", 36 + len(pcm), b"WAVEfmt ", 16, 1, 2, RATE, RATE * 4, 4, 16,
                            b"data", len(pcm)))
        f.write(pcm)
    ignored = {0xC8: "tie", 0xC9: "portamento key", 0xCA: "vibrato depth", 0xCB: "vibrato speed", 0xCC: "vibrato type",
               0xCD: "vibrato range", 0xCE: "portamento", 0xCF: "portamento time", 0xE0: "vibrato delay", 0xE3: "sweep",
               0xA0: "random", 0xA1: "variable", 0xA2: "if"}
    print("%.1f s written; %d notes" % (len(out) / RATE, used["note"]))
    print("commands used but ignored:", {n: used[o] for o, n in ignored.items() if used[o]} or "none")
    if missed:
        print("notes without an instrument:", dict(missed))


main()
