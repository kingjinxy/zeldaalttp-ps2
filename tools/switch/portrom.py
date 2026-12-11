#!/usr/bin/env python3
"""The Switch port's GBA-side changes, as a ROM image to translate (needs a `make compare` build):
- the original objects relinked with the per-player arrays moved (tools/ps2/moved.py) and the per-player pointer
  tables at a place with room for 8; the code layout doesn't change;
- the functions whose C differs in the port, compiled with -DPLATFORM_SWITCH and linked into unused ROM space, every
  reference of theirs going to the original ROM.
Writes OUTDIR/port.gba and OUTDIR/overrides.txt ("OLD NEW END NAME": rom2c.py replaces OLD with the code at NEW).

    python3 tools/switch/portrom.py OUTDIR
"""
import os, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools", "ps2"))
from moved import moved  # noqa: E402

CHANGED = {  # file: (where its compiled copy goes, extra defines, the functions taken from it)
    "fs_game": (0x08710000, [], ["sub_080383F0", "sub_08039D64", "sub_08039CD4", "sub_08052A88", "sub_08052B88", "sub_08052C0C",
                                 "sub_08055A08", "sub_0805BF9C", "sub_08037750", "sub_0803DD94",
                                 "sub_0803781C", "sub_0803E114", "DoObjectEntity", "sub_0805DD04"]),
    "file_select": (0x08780000, ["-DNONMATCHING"], ["sub_08012824", "sub_0802D9A8", "sub_0802DB24", "sub_0802DC2C",
                                                  "sub_08026B80", "sub_08026C50", "sub_080133D0"]),
    "rom2a": (0x087C0000, ["-DNONMATCHING"], ["sub_08030100", "sub_080304FC", "sub_080305BC"]),
}
HOOKS = {"ps2_as_player": 0x087E0000, "ps2_as_player_end": 0x087E0010, "ps2_port_keys": 0x087E0030,
         "ps2_dsi_stage": 0x087E0040,
         "ps2_dsi_run": 0x087E0050,
         "ps2_dsi_run_on": 0x087E0060}  # the host's (boot.c)
TABLES = 0x087F0000  # gPlayerRecordPtrs, gPlayerLinkPtrs, gPlayerBlockPtrs, 8 words each (as src/ps2/players.c)
RECORDS = 0x04001000
out = os.path.abspath(sys.argv[1])
os.makedirs(out, exist_ok=True)
os.chdir(ROOT)


def run(*a, **k):
    r = subprocess.run(a, capture_output=True, text=True, **k)
    if r.returncode:
        sys.exit("%s failed:\n%s" % (a[0], r.stderr[-2000:]))
    return r.stdout


def symbols(elf):
    r = {}
    for l in run("arm-none-eabi-nm", elf).splitlines():
        p = l.split()
        if len(p) == 3:
            r[p[2]] = (int(p[0], 16), p[1])
    return r


old = symbols("zeldaalttp.elf")
script = open("ldscript.txt").read()
for n, (a, t) in sorted(old.items()):
    if moved(a) != a:
        script += "%s = 0x%08X;\n" % (n, moved(a))
for i, n in enumerate(("gPlayerRecordPtrs", "gPlayerLinkPtrs", "gPlayerBlockPtrs")):
    script += "%s = 0x%08X;\n" % (n, TABLES + 32 * i)
open(out + "/moved.ld", "w").write(script)
run("arm-none-eabi-ld", "-T", out + "/moved.ld", "tools/agbcc/lib/libgcc.a", "tools/agbcc/lib/libc.a", "-o", out + "/moved.elf")
run("arm-none-eabi-objcopy", "-O", "binary", "--gap-fill", "0xFF", "--pad-to", "0x8800000", out + "/moved.elf", out + "/port.gba")
rom = bytearray(open(out + "/port.gba", "rb").read())

rows = [R + 0x90 * i for R in (RECORDS,) for i in range(8)]
blocks = [0x03000040 + 0x70 * i for i in range(4)] + [0x04001710 + 0x70 * i for i in range(4)]
for i, v in enumerate(rows + [r + 0x28 for r in rows] + blocks):
    rom[TABLES - 0x08000000 + 4 * i:TABLES - 0x08000000 + 4 * i + 4] = v.to_bytes(4, "little")

overrides, veneers = [], []
# sub_080078EC (the Link that R would lift) tries players 3..0: `movs r3, #3` becomes #7 (the record table has 8)
assert rom[0x78EC:0x78EE] == b"\x03\x23"
rom[0x78EC] = 7
# the game's own bug (sub_080024AC): with no free entity slot for its effect, it leaves r0 and r1 pushed, and the later
# `pop {pc}` jumps to the Link. Send that `beq` to the `pop {r0, r1}` before its target.
assert rom[0x24DA:0x24DC] == b"\x29\xd0"
rom[0x24DA] = 0x28
assert rom[0x427334:0x427338] == open("baserom.gba", "rb").read()[0x427334:0x427338]  # the "choose a game" mode handler
rom[0x427334:0x427338] = (0x087E0020 | 1).to_bytes(4, "little")  # FS only (src/fs_only.c): the host starts Four Swords
for name, (at, defines, funcs) in CHANGED.items():
    cc1 = ["tools/agbcc/bin/agbcc", "-mthumb-interwork", "-O2", "-fprologue-bugfix"]
    if name == "fs_game":
        cc1 = ["tools/agbcc/bin/agbcc", "-mthumb-interwork"]  # built without optimization (Makefile)
    src = run("cpp", "-Itools/agbcc/include", "-iquote", "include", "-nostdinc", "-undef", "-DPLATFORM_SWITCH",
              *defines, "src/%s.c" % name)
    run(*cc1, "-o", "%s/%s.s" % (out, name), input=src)
    open("%s/%s.s" % (out, name), "a").write("\t.align 2, 0\n")
    run("arm-none-eabi-as", "-mcpu=arm7tdmi", "-mthumb-interwork", "-Iasminclude", "%s/%s.s" % (out, name),
        "-o", "%s/%s.o" % (out, name))
    elf = "%s/%s.elf" % (out, name)
    # the original's definitions come first and win (muldefs): the copy's references go to the original ROM
    run("arm-none-eabi-ld", "-z", "muldefs", "--just-symbols=" + out + "/moved.elf",
        *["--defsym=%s=0x%X" % (h, a) for h, a in HOOKS.items()],
        "-Ttext=0x%X" % at, "--section-start=.rodata=0x%X" % (at + 0x50000),
        "%s/%s.o" % (out, name), "-o", elf)
    for sec in (".text", ".rodata", ".data"):
        for l in run("arm-none-eabi-readelf", "-SW", elf).splitlines():
            p = l.replace("[", " ").replace("]", " ").split()
            if len(p) > 5 and p[1] == sec and int(p[5], 16):
                a, size = int(p[3], 16), int(p[5], 16)
                run("arm-none-eabi-objcopy", "-O", "binary", "-j", sec, elf, out + "/sec.bin")
                assert rom[a - 0x08000000:a - 0x08000000 + size] == b"\xff" * size, (name, sec, hex(a), "not free")
                rom[a - 0x08000000:a - 0x08000000 + size] = open(out + "/sec.bin", "rb").read()
    # function addresses in the copy: the object's own symbols plus where its .text went
    syms = {}
    for l in run("arm-none-eabi-readelf", "-sW", "%s/%s.o" % (out, name)).splitlines():
        p = l.split()
        if len(p) >= 8 and p[3] == "FUNC":
            syms[p[7]] = at + (int(p[1], 16) & ~1)
    starts = sorted(syms.values())
    veneers += ["%08X %s" % (a, n[2:n.rindex("_veneer") if n.endswith("_veneer") else -11]) for n, (a, t) in symbols(elf).items()
                if n.startswith("__") and n.endswith(("_veneer", "_from_thumb"))]
    for f in funcs:
        a = syms[f]
        end = next((x for x in starts if x > a), a + 0x1000)
        overrides.append((old[f][0] & ~1, a, end, f))
open(out + "/port.gba", "wb").write(rom)
open(out + "/veneers.txt", "w").write("".join(v + "\n" for v in veneers))
open(out + "/overrides.txt", "w").write("".join("%08X %08X %08X %s\n" % o for o in overrides))
print("portrom: %d functions replaced" % len(overrides))
