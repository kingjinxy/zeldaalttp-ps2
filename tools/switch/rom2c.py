#!/usr/bin/env python3
"""Experiment for the Switch port: every Thumb function of the matching ROM as C in GBA address space (gstate2c's
decoder on the linked bytes: no relocations, every address a number), so a 64-bit host runs it with a memory model of
its own (tools/switch/rt.h).

    python3 tools/switch/rom2c.py OUTDIR [PORTDIR]   # needs zeldaalttp.elf and baserom.gba

PORTDIR (tools/switch/portrom.py): translate the port's ROM instead, with its changed functions in place of the originals.
"""
import os, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import gstate2c as g  # noqa: E402

BASE, CODE_END, PER_FILE = 0x08000000, 0x08137B04, 300
out = sys.argv[1]
os.makedirs(out, exist_ok=True)
port = sys.argv[2] if len(sys.argv) > 2 else None
ROMFILE = port + "/port.gba" if port else os.path.join(ROOT, "baserom.gba")
rom = open(ROMFILE, "rb").read()
names = {}  # offset -> symbol name, of every Thumb function
labels = set()
aliases = {}  # every function name -> offset
for l in subprocess.run(["arm-none-eabi-readelf", "-sW", port + "/moved.elf" if port else os.path.join(ROOT, "zeldaalttp.elf")], capture_output=True,
                        text=True, check=True).stdout.splitlines():
    p = l.split()
    if len(p) >= 8 and p[7].startswith("_08"):  # a label: jump tables and other functions come in here
        labels.add(int(p[1], 16) & ~1)
    if len(p) >= 8 and p[3] == "FUNC":
        a = int(p[1], 16)
        if a & 1 and BASE <= a - 1 < CODE_END:
            names.setdefault(a - 1 - BASE, p[7])
            aliases[p[7]] = a - 1 - BASE
starts = sorted(names)
ends = dict(zip(starts, starts[1:] + [CODE_END - BASE]))
overrides, veneers, byName = {}, {}, {}
if port:
    byName = aliases
    for l in open(port + "/overrides.txt"):
        old, new, end, n = l.split()
        old, new, end = int(old, 16) - BASE, int(new, 16) - BASE, int(end, 16) - BASE
        overrides[old] = new
        names[new], ends[new] = n, end
    veneers = {int(a, 16) - BASE: n for a, n in (l.split() for l in open(port + "/veneers.txt"))}
    starts = sorted(set(starts) | set(overrides.values()))
fn = {o: "f_%08X" % (BASE + o) for o in starts}  # unique names (the ELF has repeated static ones)
gsnames = set(fn.values())
g.RAM_CODE_CHECK = False
HOOKS = ["hook_ps2_as_player", "hook_ps2_as_player_end", "hook_ps2_port_keys",
         "hook_ps2_dsi_stage", "hook_ps2_dsi_run", "hook_ps2_dsi_run_on"]  # boot.c
gsnames |= set(HOOKS)


def call_name(name, start, t):
    if t in veneers:  # a copy's call into the original ROM, too far for a bl
        n = veneers[t]
        if n.startswith("_call_via_"):
            return n
        if "hook_" + n in HOOKS:
            return "hook_" + n
        t = byName[n]
    return names[t] if names.get(t, "").startswith("_call_via_") else fn.get(t)


g.raw_call_name = call_name

taken = {a - BASE for a in labels if BASE <= a < CODE_END}
# and every address in the code that a ROM word names (function pointers, jump tables, code kept as bytes); data that
# only looks like one doesn't decode from there and is dropped
whole = rom
for o in range(0, len(whole) - 3, 4):
    a = int.from_bytes(whole[o:o + 4], "little")
    if BASE + 0xC0 <= a < CODE_END:
        taken.add((a & ~1) - BASE)
for o in starts:  # pass 1: branches into other functions are entries there
    try:
        taken |= g.translate(rom, {}, o, ends[o], fn[o], taken, gsnames, set(), set(), "rom")[2]
    except Exception:
        pass
done, failed, swis = [], [], set()
for o in starts:
    if o in overrides:  # the port's version, wherever the original is called from
        done.append((o, ["", "void gs_%s(u32 e) { if (e) gstate_bad(0x%08Xu + e); gs_%s(0); }"
                         % (fn[o], BASE + o, fn[overrides[o]])], {0}))
        continue
    try:
        body, entries, _ = g.translate(rom, {}, o, ends[o], fn[o], taken, gsnames, set(), swis, "rom")
    except Exception as e:  # shortcut: any decoder error counts as "not translated"; the report lists the reasons
        failed.append((o, "%s: %s" % (type(e).__name__, e)))
        continue
    done.append((o, body, entries))

ok = {o for o, _, _ in done}
head = ['#include "rt.h"']
head += ["void gs_%s(u32);" % fn[o] for o in starts] + ["void gs_%s(u32);" % h for h in HOOKS]
head += ["#define %s__base ((u8 *)0x%08Xu)" % (fn[o], BASE + o) for o in starts]
head += ["#define gstate_swi_rom_%X() gba_swi(0x%X, &gCpu.r[0], &gCpu.r[1], &gCpu.r[2], &gCpu.r[3])" % (k, k) for k in sorted(swis)]
open(os.path.join(out, "funcs.h"), "w").write("\n".join(head) + "\n")
for i in range(0, len(done), PER_FILE):
    lines = ['#include "funcs.h"', "#define sp (gCpu.r[13])"]
    for _, body, _ in done[i:i + PER_FILE]:
        lines += body
    open(os.path.join(out, "code%02d.c" % (i // PER_FILE)), "w").write("\n".join(lines) + "\n")
tab = ['#include "funcs.h"']
tab += ['void gs_%s(u32 e) { (void)e; gba_untranslated("%s"); }' % (fn[o], names[o]) for o, _ in failed]
rows = {}
for o, _, entries in done:
    for e in entries | {0}:
        if e < ends[o] - o:
            rows[BASE + o + e] = (fn[o], e)
for o, _ in failed:
    rows[BASE + o] = (fn[o], 0)
tab.append("const struct Entry gEntries[] = {")
tab += ["    { 0x%08Xu, gs_%s, 0x%X }," % (a, f, e) for a, (f, e) in sorted(rows.items())]
tab += ["};", "const int gNumEntries = sizeof(gEntries) / sizeof(gEntries[0]);"]
open(os.path.join(out, "table.c"), "w").write("\n".join(tab) + "\n")
open(os.path.join(out, "trace_list.txt"), "w").write("".join("%08X\n" % (BASE + o) for o in starts if o in ok))
open(os.path.join(out, "report.txt"), "w").write("".join("%08X %s %s\n" % (BASE + o, names[o], e) for o, e in failed))
print("rom2c: %d functions, %d translated, %d not" % (len(starts), len(done), len(failed)))
