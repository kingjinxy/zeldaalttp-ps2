#!/usr/bin/env python3
"""Converts a DSi input recording to the PC host's input file (tools/switch/boot.c: `--inputs0 FILE`, lines "FRAME KEYS").

    tools/dsi_inputs.py MOVIE.bk2 OUT.inputs [--stage-from N] [--offset N] [--first N]

MOVIE is a BizHawk movie (.bk2, a zip with "Input Log.txt"; BizHawk's NDS core is melonDS, DSi mode is a sync setting) or a
plain text file of lines "FRAME BUTTONS" in BizHawk's characters (U D L R directions, S start, s select, A B Y X, l r shoulders). Frames count from the
movie's first frame. OUT's frame = movie frame - --first + --offset, so --offset is the host frame of the movie's first frame.
Only changes are written ("-" = nothing held).

Buttons follow the port's controls (docs/Running Walkthrough.md step 115; tools/switch/nx.h keys()):
  in a stage (from --stage-from): A (interact, lift) -> GBA R, B (sword) -> GBA B, Y (item) -> GBA A, Select (map) -> GBA L,
      Start -> GBA Start; X (whistle) and the L/R Link swap have no GBA key and are dropped
  in menus (before it): A -> GBA A, B -> GBA B, Start/Select as they are, L/R -> GBA L/R
The directions are the same. Which frame a stage begins on is not in the movie: pass the movie frame of the first stage frame.

shortcut: the movie's own timing (59.83 Hz DSi, loads) isn't adjusted; the host runs 59.73 Hz and enters stages by its own
path, so the offset is only right at one point. When it drifts, re-anchor with several --offset runs or record from the stage.
"""
import argparse, io, sys, zipfile

# host input letters (boot.c read_inputs): A B s(elect) S(tart) r(ight) l(eft) U D R(shoulder) L(shoulder)
MENU = {'A': 'A', 'B': 'B', 'select': 's', 'start': 'S', 'right': 'r', 'left': 'l', 'up': 'U', 'down': 'D', 'R': 'R', 'L': 'L'}
STAGE = {'A': 'R', 'B': 'B', 'Y': 'A', 'select': 'L', 'start': 'S', 'right': 'r', 'left': 'l', 'up': 'U', 'down': 'D'}
NAMES = {'Up': 'up', 'Down': 'down', 'Left': 'left', 'Right': 'right', 'Start': 'start', 'Select': 'select',
         'A': 'A', 'B': 'B', 'X': 'X', 'Y': 'Y', 'L': 'L', 'R': 'R'}
CHARS = {'U': 'up', 'D': 'down', 'L': 'left', 'R': 'right', 'S': 'start', 's': 'select', 'B': 'B', 'A': 'A', 'Y': 'Y', 'X': 'X',
         'l': 'L', 'r': 'R'}  # the text format: BizHawk's own letters, but l/r for the shoulders (U D L R are the directions)


def bk2_frames(path):
    """[set of held button names] per frame, from BizHawk's Input Log.txt (a section per controller, '#' in LogKey)."""
    log = zipfile.ZipFile(path).read('Input Log.txt').decode().splitlines()
    key = next(l for l in log if l.startswith('LogKey:'))[7:]
    sections = [s.strip('|').split('|') for s in key.split('#') if s.strip('|')]
    print('LogKey sections:', sections, file=sys.stderr)
    frames = []
    for l in log:
        if not l.startswith('|'):
            continue
        parts = l.strip('|').split('|')
        held = set()
        for names, text in zip(sections, parts):
            # buttons are one character each, in LogKey order; analog fields (Touch X/Y...) are numbers after them
            buttons = [n for n in names if not n.endswith((' X', ' Y')) and n not in ('Touch', 'Power', 'LidOpen', 'LidClose')]
            for n, c in zip(buttons, text):
                if c not in '. ' and n in NAMES:
                    held.add(NAMES[n])
        frames.append(held)
    return frames


def text_frames(path):
    last, frames = set(), {}
    for l in open(path):
        w = l.split()
        if len(w) == 2 and w[0].isdigit():
            last = set() if w[1] == '-' else {CHARS[c] for c in w[1]}
            frames[int(w[0])] = last
    n = max(frames) + 1 if frames else 0
    out, cur = [], set()
    for i in range(n):
        cur = frames.get(i, cur)
        out.append(cur)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('movie'), ap.add_argument('out')
    ap.add_argument('--stage-from', type=int, default=0, help='movie frame the stage controls begin at (default: from the start)')
    ap.add_argument('--offset', type=int, default=0, help='host frame of the movie frame --first')
    ap.add_argument('--first', type=int, default=0, help='first movie frame to use')
    a = ap.parse_args()
    frames = bk2_frames(a.movie) if a.movie.endswith('.bk2') else text_frames(a.movie)
    out, prev = [], None
    for i in range(a.first, len(frames)):
        table = STAGE if i >= a.stage_from else MENU
        keys = ''.join(sorted(table[b] for b in frames[i] if b in table)) or '-'
        if keys != prev:
            out.append(f'{i - a.first + a.offset} {keys}')
            prev = keys
    open(a.out, 'w').write('\n'.join(out) + '\n')
    print(f'{len(frames) - a.first} frames, {len(out)} changes -> {a.out}', file=sys.stderr)


if __name__ == '__main__':
    main()
