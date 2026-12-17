# Running walkthrough

## Step 1: project setup (2026-11-15)

- Copied the USA ROM as `baserom.gba` (SHA-1 matches `checksum.sha1`), EU and JP as `baserom_eu.gba` and
  `baserom_jp.gba` (reference only; all ignored by `*.gba`).
- Cloned `zeldaret/tmc` and `Jyhsus/FourSwordsRecomp` into `reference/`, excluded in `.git/info/exclude`.
- State of the decomp: about 305 functions in C, about 7,430 still in `asm/`, about 4.9 MB of data still
  `.INCBIN` from the base ROM. Not yet built: agbcc and binutils missing.
- Adapted the agent rules from `../tp-ps2/CLAUDE.md` into `CLAUDE.md`; copied `archive_conversation.py`.

## Step 2: matching build (2026-11-15)

- User installed `binutils-arm-none-eabi`, `libpng-dev`, `pkg-config`, `mgba-qt`.
- Built pret/agbcc (cloned to `reference/agbcc`), installed into `tools/agbcc` with its `install.sh`.
- First `make compare` failed at link with ~100 undefined symbols. Cause: the Makefile's `CPP` is
  `$(DEVKITARM)/bin/arm-none-eabi-cpp`, which Debian's binutils package doesn't have; the
  `cpp | agbcc` pipe hid the error, so every C file compiled to an empty `.s`.
- Fix: `CPP` falls back to the host `cpp` without devkitARM, and `SHELL := /bin/bash -o pipefail`
  so a failing pipe stops the build. `make compare` now prints `zeldaalttp.gba: OK`.

## Step 3: boot straight into Four Swords, headless mGBA runner (2026-11-15)

- `tools/mgba_run`: mGBA 0.10.5 built from source as a static library in `reference/mgba` (the Debian
  mgba-qt 0.10 can't load scripts from the command line, and no dev package was installed). Runs a ROM
  with a button script, writes PNGs and RAM dumps at chosen frames, prints a byte when it changes.
  3,000 frames take 3 s.
- Normal ROM, mashing A/Start with an empty save: mode `0x03006D10` 0 → 8 (file select, frame 324) →
  6 (CHOOSE A GAME, 838) → 13 (LttP, 938; the cursor starts on LttP).
- First `FS_ONLY` try put an early `return` into `sub_0803074C`: white screen, mode stuck at 0. The
  extra bytes moved all later code, and the `.INCBIN` data still holds fixed code addresses. The ROM is
  not shiftable yet (now a Phase 2 item).
- Working version: mode-table entry 6 (`gUnknown_0842731C` in `src/main.c`) points to
  `fs_only_choose_game` in `src/fs_only.c`, which the ldscript places at `0x08700000`, past the end of
  the ROM's data (`0x08645BE5`). Nothing else moves. Trace: 8 → 6 (frame 838) → 9 (839), then the Four
  Swords title and "Linking with other systems…". `make compare` still matches.
- Makefile: `FS_ONLY=1` adds `-DFS_ONLY`; `.cppflags` records the flags so switching rebuilds the C.

## Step 4: linked GBAs in the mGBA runner (2026-11-15)

- `tools/mgba_run --players N` (1-4) links GBAs with mGBA 0.10.5's lockstep SIO driver. The host callbacks
  are a C port of mgba-qt's `MultiplayerController.cpp`.
- First version ran each GBA on its own `mCoreThread`, as mgba-qt does. Problems on the way:
  - Crash in `GBASIOLockstepNodeUnload` from `GBAReset`: the driver was attached before the first reset,
    which unloads it. Attach after the reset.
  - Threads exited at frame 0 / hung: the runner was compiled without the library's feature defines
    (`ENABLE_SCRIPTING`, `USE_DEBUGGERS`, ...) and `NDEBUG`, which change `mCoreThread` and lockstep struct
    layouts. `tools/mgba_run.sh` now force-includes `build/include/mgba/flags.h` and sets `-DNDEBUG`.
  - Then it linked, but RAM after 6,000 frames differed on every run, and 1 run in 5 segfaulted: thread
    scheduling decides where link transfers land. Not usable as a reference.
- Final version: no threads. All GBAs run on one thread in a fixed order, one `core->runLoop` each,
  skipping GBAs the link has put to wait (mgba-qt only parks a thread between `runLoop` calls, so this is
  the same logic in a fixed order). Five runs: identical RAM, no crashes.
- Result with `FS_ONLY` and A/Start mashing: 2 and 4 GBAs go 8 → 6 → 9 → 5 (frame 1288) → 2 (1438, in game)
  on the same frames; 4 Links on screen; "P1 PAUSE!" on the other GBAs when GBA 1 pauses. FourSwordsRecomp
  needed a link timing override (its DESIGN.md §9); mGBA 0.10.5 did not.
- 2 GBAs × 6,000 frames: 5.4 s. 4 GBAs × 3,000 frames: 6.5 s.

## Step 5: reachability map and coverage (2026-11-15)

- `tools/reach.py`: call graph from the linked ELF. Edges: Thumb/ARM `BL`, and every aligned word in a
  function (literal pools, jump tables) that points at a function or ROM data; a data object (one data
  symbol to the next) passes on every pointer it holds. LttP cut: the mode-13 handler `sub_0800B69C`.
  - First result had `AgbMain` unreachable: `_start` and other ARM routines are untyped global labels, not
    `FUNC` symbols. Counted as functions now.
  - Result: 5,411 of 7,780 functions (65% of code bytes) with LttP cut, 99% without. Still includes LttP
    sprites: `--why` showed the path runs through `gUnknown_0854F7E8`, a 990 KB `.INCBIN` blob. Eight
    blobs over 64 KB; until they're split into labelled data, the static map is an upper bound.
- `mgba_run --coverage FILE`: bitmap of executed ROM halfwords. Getting the same run as without it took
  three tries: `core->step` per instruction stalled the link at the lobby (step runs one more instruction
  after an event put the GBA to wait); processing events separately linked but gave different RAM (GBAs
  interleaved per instruction instead of per event slice). Final: `ARMRunLoop` re-implemented with
  `core->step` inside the slice; same RAM as a normal run, 3,000 frames × 2 GBAs in 3.5 s.
- Lobby run (2 GBAs, mashing to the pause menu): 657 functions executed. 10 of them (`rom1.s`,
  `0x080074D4`–`0x08008EFC`) aren't in the static map: called via `ldr r1, [sl, #0x2c]`, a function table
  in RAM whose entries don't appear as words in the ROM.

## Step 6: per-function decomp layout, -O0 Four Swords code (2026-11-15)

- `tools/asm_split.py asm/X.s NAME`: one `.inc` per function in `asm/non_matching/NAME/`, included from
  `src/NAME.c` by top-level `asm(".include ...")` lines (checked first: agbcc keeps top-level asm in source
  order between C functions). Top-level asm instead of tmc's `NAKED` functions means no C declarations for
  undecompiled functions, so nothing clashes with header prototypes. Where `src/NAME.c` already existed
  directly before `asm/X.o` in the ldscript, the includes are appended to it. All chunks stay one assembly
  unit, so labels shared between functions still work. `make compare` matches; `FS_ONLY` ROM unchanged.
- Makefile: `src/%.o` depends on `asm/non_matching/%/*.inc` (`.SECONDEXPANSION`), as `SCANINC` isn't in
  this repo.
- Prologues show two compiler settings: `-O2` everywhere except `0x0803668C`–`0x080668E4`, where functions
  start `push {r7, lr}; mov r7, sp` (agbcc without `-O2`; checked by compiling). That region holds the
  mode 1 and 2 handlers (Four Swords game). Moved to `src/fs_game.c` (915 functions), built without `-O2`.
  Four functions inside it are `-O2` (`sub_08039288`, `sub_0803E518`, `sub_0804721C`, `sub_0804BD9C`).
- First decompiled functions, all matching: `sub_08036760`, `sub_080368C0` (fs_game, -O0),
  `sub_08011408` (file_select, -O2).

## Step 7: first decomp batches (2026-11-15)

- 122 fs_game functions matching, plus `sub_08011408` (file_select). 99 of them are entity dispatchers
  (`table[this->field](this)`) generated from one exact template; the rest by hand.
- Helpers: `tools/declare.py` turns the `//extern gUnknown_X;` / `//sub_X();` placeholders in
  `variables.h`/`functions.h` into declarations; `tools/first_diff.py` names the symbol at the first
  differing byte. When code size changes, the first `sub_XXXXXXXX` no longer at its own address (names
  encode the original address) points at the function that grew or shrank.
- -O0 idioms seen so far: a byte cleared with `ldrb; and #0; strb` is an 8-bit bitfield write
  (`u8 x : 8`); `add r0, r1, #4` before a store is `p[1]` on a `u32 *`, not a struct field;
  `CpuSet` with control `0x01000000`/`0x05000000` bits is `CpuFill16`/`CpuFill32`.
- Left for later: `sub_08059A44` writes `gUnknown_03000520` fields as bitfields, but that struct is shared
  with -O2 C code; needs checking that a bitfield doesn't change those matches.
- Remaining: 532 of the executed functions (120 in fs_game), 7,271 asm functions overall.
- Batch 3: 5 more (fs_game 127 of 915). `struct Entity;`/`struct Manager;` are now forward-declared in
  `types.h`: without it, each `struct Entity *` in `variables.h` was a new type scoped to that parameter
  list (agbcc warned "incompatible pointer type"). `struct Manager` (entity.h) for `DoManagerEntity`.
  Skipped: `sub_0803F550` calls a bare address (`bl 0x0800238C`) with no symbol.

## Step 8: tmc matching and code-shape groups (2026-11-15)

- `tools/tmc_match.py`: compiles all 619 tmc C files with our agbcc (all compile) and compares function
  code with BL targets and pc-relative literal words masked. 678 matches, but only 20 of 32+ bytes: the
  engine code diverged. Real matches are library code (m4a sound driver, EEPROM, one save checksum) and a
  few tiny helpers. The call/literal pairs name some of our functions: `0x08003594` GravityUpdate,
  `0x0803CC20` ProcessMovement2, `0x08009924` ShowNPCDialogue.
- m4a: our function sizes line up with pokeruby's m4a.c (2002) better than tmc's (2004), but neither
  fully; Four Swords has an in-between version. Left in asm; the port can use pret's m4a C.
- 543 empty functions (`bx lr`) and 99 -O2 entity dispatchers decompiled from templates.
- `tools/clusters.py` groups remaining functions by masked code; `tools/cluster_fill.py` fills one C
  template per group with each member's callees and literals. 193 functions from 6 groups. Lessons:
  agbcc folds `&gRam + const` into one literal unless it's a struct field access (`gRam.unk1052[a]`), so
  `gRam` arrays got split to the offsets the code uses; a `u8` field read must stay `ldrb` (cast `(u8)`
  for the `s8` field `unk1062`).
- Found 34 KB of code still raw `.INCBIN` (15 blobs, mostly rom1), including tmc's `ShowNPCDialogue` at
  `0x08009924`; 28 template-ready callers wait for it to be disassembled.
- Totals: 1,349 of 7,780 functions in C; 513 of the 657 executed functions left (115 in fs_game).

## Step 9: disassembling the code that was still .INCBIN (2026-11-15)

- `tools/disasm_blob.py INC [--arm]`: entry points from the blob start, BLs anywhere in the ROM, and odd
  (Thumb) pointers anywhere in the ROM, including data tables; recursive descent marks code, literals and
  switch tables; objdump's instructions in unified syntax; the result is linked at its ROM address and
  compared byte for byte, and any instruction that doesn't reproduce becomes a raw .2byte/.4byte. One .inc
  per entry point.
- Problems on the way: `THUMB_FUNC_START` aligns to 4, but this hand-written code has functions on 2-byte
  boundaries (new `THUMB_FUNC_START_NOALIGN` macro); a switch table of odd pointers needed `label+1`;
  the blob start sometimes already had a label; a blob in the middle of a file needs the text after it
  moved behind the new chunks; and the original rom1 asm switches to `.syntax unified` at
  `0x080007C4` for good, so the closing `.syntax` must restore the mode in effect, not assume divided.
- Result: all 15 blobs (34 KB) disassembled, 249 new functions, `make compare` matches. The ARM IWRAM
  code at `0x08008FA4` and the m4a block at `0x081339C4` included. `ShowNPCDialogue` is now
  `sub_08009924`.

## Step 10: hand-decompiling executed Four Swords functions (2026-11-15)

- 17 more fs_game functions by hand, all matching on the first or second try. fs_game executed left: 98;
  fs_game left: 746; all asm left: 6635.
- Entity reshaped from what the -O0 code accesses: `x`/`y`/`z` at 0x30/0x34/0x38 as tmc's
  `union SplitWord` (the earlier `unk32` was `x.HALF.HI`), `unkC` (s32), `unk18`, `unk1E` nibbles,
  `unk50`, `unk52`, `unk54` (Entity *), `unk5E`. The 2-bit field at 0x1C needs a `u32` container:
  agbcc reads u32 bitfields with `lsl #30; lsr #30`, u8 ones with `and #3` plus a u8 truncation.
- `gUnknown_02016D60` is an overlay area: the menu code reads s16 values at +0x20, Four Swords a pointer.
  Four Swords uses an ldscript alias, `gUnknown_02016D60_fs`, with its own struct.
- Found: the Makefile didn't rebuild C files when a header changed (no SCANINC), so a header edit could
  leave a stale object and hide a mismatch. Every C object now depends on all headers.
- (2026-11-16) Batches 62-66, 33 more fs_game functions. When a byte or halfword field at a large offset
  is written with the bitfield pattern but the shared `Entity` layout can't change yet (0x60, 0x6E, 0x76),
  a cast to `struct { u8 pad[N]; u16 v : 16; } *` gives the original's `add rX, rY, #0` field pattern, where
  a `struct BitU16 *` built from an address doesn't. A pointer plus an offset added without scaling is
  `&((u8 *)p)[off]`. Named `Struct03006C80.unk6`/`unk8` (stage and score thresholds 999/2999/4999) and
  `Struct02016D60_fs.unk9`/`unkA`. fs_game: 395 functions left in asm (of 915); all code: 6,284 left.

- (2026-11-16, later) Batches 67-103, 155 more fs_game functions (the user asked to keep going until
  everything is in C). What made the remaining ones match:
  - `struct BitU16A { u16 v : 16; } __attribute__((packed, aligned(2)))` is a 2-byte element with halfword
    access, so arrays the original writes with the bitfield pattern can be typed (the link input ring buffer
    `gUnknown_0200B1D0`, now done in `sub_08037750` through a `struct LinkKeys` view with an 11-bit field).
  - Where a shared array or field is plain in -O2 code but bitfield-written in -O0 code, an ldscript alias
    gives the -O0 view (`gUnknown_03005E10_b`, `gUnknown_03000940_b`, `gUnknown_0200B1D0_k`,
    `sub_0802C12C_int` for a caller that had no prototype). Use the same alias for reads and writes in one
    function, or the literal pool gets a second entry.
  - `BITU16_AT(base, off)` / `BITU8_AT` cast macros give the large-offset field pattern for single bytes or
    halfwords the shared struct still has as padding or as a wider field.
  - Order of operands decides load order: `a->f + b` loads `a` first but `b` before the field; `x |= y`
    computes the address of `x`, then `y`, then loads `x`. Pointer subtraction that shows `lsr` is
    `((u32)p - (u32)base) >> 1`. `p->f` through `unk3000000` (a struct at 0x03000000) keeps the base and
    offset separate where a constant address is folded.
  - Control flow: `if (c) return;` shows as `b!c next; b end`; `continue` the same; a switch with one case
    and `default: break;` gives the extra jump; `case 0: default:` puts 0 in the compare chain.
  - `sub_08008F78` is code after a 16-byte table at the start of `sub_08008F68`'s .inc; it now has a label.
    `sub_08003828` is `GetNextFrame`.
  Deferred (left in asm): `sub_0803D134` (agbcc folds `v - (x - 1)`), `sub_0803A5DC` (a max() whose select
  happens before the store), `sub_08038238` (a CpuFastSet source that is never stored), plus the earlier list.
  fs_game: 240 left in asm (of 915); all code: 6,129 left.

- (2026-11-16, later) Batches 104-131, 74 more fs_game functions. New findings:
  - `& 0x7FF` on a u16 compiles to `lsl #21; lsr #21`, so the 11-bit reads of the link ring buffer and the
    map tiles need no bitfield struct (the `LinkKeys` view was dropped again).
  - A `beq body; b end` pair is also what a long `if` body produces (Thumb conditional branches reach only
    ±256 bytes), not only `if (...) return;`. Check the body length before reaching for `return`.
  - Masks: `x.HALF.HI & ~15` (signed field) gives `mov #15; bic`; the unsigned view folds to an `and` with a
    literal. `x += (rand & 3) - 2` gives the register order `x = x + 254 + ...` doesn't.
  - `struct MapDataB` (tiles as BitU16A, then one BitU8A per tile at 0x2004) for -O0 writes to the map,
    `S16_AT/U16_AT/U8_AT/S8_AT` for plain reads at an offset.
  - `sub_080012A0` and `sub_08008F78` are entry points inside other .inc files; they now have labels.
  fs_game: 166 left in asm (of 915); all code: 6,055 left.

## Step 11: recording play sessions (2026-11-15)

- `mgba_run --play DIR` (SDL2): both GBAs side by side, real-time pacing, GBA 1 on WASD (F=A G=B R=L T=R
  1=Start 2=Select), GBA 2 on the arrows (/=A .=B ;=L '=R Enter=Start RShift=Select). Inputs are
  recorded in the replay format; `--saveP` files are now read into memory only, so replays are exact.
- First build attempt didn't happen: under `set -e`, `SDL=$(pkg-config ...)` failing exits the build
  script silently, so the old binary ran. `|| true` fixed it.
- Skipping the intro: `--save-states FRAME` writes each GBA's save state plus its EEPROM (states don't
  include EEPROM) and `--start DIR` loads them. `tests/intro_linked.inputs` gets two GBAs from empty saves
  to Choose a Stage (mode 5); states at frame 1600 are `recordings/start_linked` (local only).
  Check: continuous run vs states + 600 frames: same mode changes on the same frames, RAM identical except
  20 bytes of GBA 2's stack (0x03007D21-0x03007E80, mid-frame leftovers); runs from states repeat exactly.
- Session 1: 44,522 frames, one stage (mode 2 from frame 1752, back to Choose a Stage at 44297). Replay
  (1 m 37 s with coverage) reaches the same end screen; EEPROM equal (but unchanged during play, so a weak
  check). Coverage with the lobby run: 1,135 functions executed, 939 of them still asm (219 in fs_game).
- Step 11 batches: 14 more fs_game functions matching (Entity `unk4C`; `gUnknown_03006C80` has 9 eight-byte
  entries at +0x28 indexed by Entity.form). A callee's return type shows in the caller: `lsl r2, r0, #24;
  lsr r1, r2, #24` right after the call means the callee returns u8. Executed fs_game functions still asm
  (lobby + session 1): 205; fs_game: 732; all asm: 6621.
- More batches (all matching): CreateObject (`sub_0804C8A8`, tmc name) and a sibling, ProcessMovement2
  (names Entity `speed` 0x0C and `direction` 0x2B), DoObjectEntity, the 8.8 fixed-point helpers, list
  setup at `gUnknown_03005060`. Lessons: a `u16 *` indexed `t[1]` shows as an add before the load (struct
  fields don't); a callee without a prototype gets no argument conversion, so the original's casts are
  explicit; unoptimized agbcc allocates unused locals, so a too-small frame means a missing local;
  `x &= 0` and an 8-bit bitfield store of 0 compile the same. Overlay areas used differently by Four
  Swords get ldscript aliases (`gUnknown_0201ED90_fs`). Executed fs_game left: 151; fs_game: 678; all: 6567.
- More batches. The player input swap (`sub_0803DBD4`: each Link runs with that player's buttons from
  per-player arrays, which the port will fill from each pad). `CreateObject` is an ldscript alias of
  `sub_0804C8A8` without a prototype: the original callers were in other source files and pass
  unconverted arguments, which a prototyped call can't reproduce. tmc-style `SplitWord.HALF_U` (unsigned
  view; some code reads positions with ldrh). An explicit `return;` at the end of a function shows as an
  extra branch to the epilogue. Deferred (in asm, tried and noted): `sub_0804E394` (argument narrowing),
  `sub_0803D770` (add operand order), `sub_0803CD8C`, `sub_08056D40`/`sub_08055FA0` (bitfield writes
  to the shared BGConfig struct). Executed fs_game left: 115; fs_game: 642; all: 6531.
- Commit `6a0ac77` did not match: `tools/first_diff.py` exited 0 on a difference and a chained commit ran.
  Fixed in the next commit (`feed8e7`); `first_diff.py` now exits 1, and commits are gated on
  `make compare` printing OK.
- Lessons: a raw ROM address in a literal pool may have been a symbol in the original (different
  register allocation); give it an ldscript symbol (`gUnknown_0800A49C`). A field at a large offset
  shows `add rX, rY, #0` before the constant add (`struct MapData.unk5004`), a 2-D array `[i][1]`
  adds the column before the row. agbcc rounds structs up to 4 bytes on ARM, and `packed` makes it
  assume unaligned access, so arrays whose u16 elements are written with the bitfield pattern can't be
  typed yet (`sub_08037750`, the link input ring buffer `gUnknown_0200B1D0[4][16]`, deferred).
  Executed fs_game left: 99; fs_game: 626; all: 6515.
- Switched from executed-first to smallest-first across all of fs_game (the port needs all of it, and the
  remaining executed functions are long): 10-17 matching functions per batch instead of 2-3. Found along the
  way: the 0x14-byte records at `gUnknown_0202A7E0` are script interpreters (script pointer at +0x10,
  commands read halfword arguments and advance it); `gUnknown_0201F020` has the layout of
  `gUnknown_0200B320` (alias `gUnknown_0201F020_fs`); Entity 0x68/0x70 are word/byte unions; a pointer to
  a non-packed `struct BitU16` handles bitfield writes through a pointer. fs_game: 531 functions left in
  asm (of 915); all code: 6,420 left (of 7,894 incl. the disassembled blobs).

## Step 12: machine translation of the remaining asm to C (2026-11-16)

Hand-matching cost several thousand tokens per function, with about 6,000 functions left. The user chose
two cheaper tracks: (1) translate all remaining asm to C mechanically for the PC/PS2 build, and (2) a
draft generator for the regular -O0 Four Swords code, to speed up matching decomp.

- `tools/thumb2c.py OUTDIR` reads every `asm/non_matching/*/*.inc` that a `src/*.c` still includes and
  writes `OUTDIR/NAME_tr.c`. Each function becomes `void f_tr(void)` working on `gba_cpu` (registers and
  flags, `include/gba_tr.h`) with locals copied in and out around calls, plus a C-ABI wrapper
  `u32 f(a, b, c, d)` for decompiled callers. Memory goes through `RD*`/`WR*`, symbols through `SYM()`,
  branches are `goto`, switch tables (`mov pc, rN`) are a `switch` on the target address, `bl` sets `lr`
  to the real return address.
- First model (C ABI only: r0-r3 in, r0 out) failed on the hand-written engine code in rom1, which passes
  values in r1-r7 and the carry flag (`push {r1}; bl ...; pop {r1}; lsrs r1, #1; bcc`). Hence the shared
  register file.
- Other things the hand asm does: `bx r4` through a function table (only `pop {rN}; bx rN` and `bx lr`
  are returns), functions that run on into the next function at the end (now a tail call),
  calls and branches to addresses inside other functions (now extra entry points `sub_ADDR`), loads from
  another file's literal pool and raw `ldr rN, [pc, #n]` (read from the ROM image; a value equal to a
  symbol's address becomes that symbol).
- GBA libc functions (`memcpy`, ...) clash with the host's names; the checker renames them.
- Result: 5,985 of 6,002 asm files translate and compile with gcc. Not translated (stubs that call
  `gba_untranslated`): 4 ARM files, 4 `add rN, pc`, 2 jumps without a table, 7 that end in raw `.byte`s.
- **Check against mGBA** (`tools/tr_check.py`, `tools/tr_check.c`, `mgba_run --trace`): mgba_run records
  registers and all memory at entry and at return for the first calls of each function (GBA 0 only;
  calls an interrupt breaks into are dropped). `tr_check` replays each call through the translated C in
  GBA address space (memory in arrays, the ROM image, SWIs CpuSet/CpuFastSet/Div/Sqrt/LZ77, immediate DMA)
  and compares r0, r4-r11, sp and all RAM/VRAM/OAM/palette (I/O and the stack below sp excluded). Calls
  into decompiled C can't be replayed there and are skipped.
- First trace (6,000 frames of session 1): 165 calls identical, 0 different, 24 skipped.
- A capture used to wait for its function to return, so one call that never returns (the main loop)
  blocked all later captures; now captures are dropped on an interrupt or after 2 million instructions.
- More translator fixes found by the traces: `mov lr, rM; bx rN` is a call whose return lands at rM (a
  continuation: call rN, then the code at rM); a `bx r3` reached by `bl` is a veneer, not a return;
  `.align` padding must be counted for addresses; unaligned `ldr`/`ldrh`/`ldrsh` behave as on the ARM7TDMI
  (rotate / sign-extend a byte) and the animation code relies on it; code left as `.byte` is decoded from
  the ROM; instructions that can't be translated become `gba_bad_insn` traps (406, mostly data decoded as
  code) instead of failing the whole function; odd ROM words pointing into code become entry points
  (function tables). The tracer only starts a capture on a real call (BL just before, or a `bx` that is
  not a return into a continuation).
- Trace of the whole session 1 (44,522 frames, up to 3 calls per function): **1,214 calls identical to
  mGBA, 4 different** (`sub_0800A810`, `sub_0800A830`, not looked at yet), 277 skipped (208 call decompiled
  C, which the checker can't run; 39 an indirect call into `.byte` data at 0x08134177; RAM code at
  0x03006D19).

### Draft generator for -O0 code (2026-11-16)

- `tools/o0_draft.py FUNC...`: symbolic execution per basic block of the -O0 asm. Stack slots become
  locals, loads/stores become field accesses (Entity names from `entity.h`), bitfield read-modify-writes
  collapse to one assignment marked `/* bf */`, `bl` becomes a call with the arguments written since the
  last statement, `cmp` + branch becomes `if (...) goto`. Not compilable; it replaces reading 200 lines of
  asm with ~40 lines of C.
- Result: 25 fs_game functions matched in this part of the session, most on the first or second build
  (before: several attempts each). Still read from the asm: conditional expressions (`?:`), jump-table
  switches, loops through registers.
- Lessons: `<< N` vs `* N` still needs the asm (a copy before `lsl` means `*`); a `bx`/`b end` before an
  `else` shows explicit `else` blocks (sub_08055460); `do ... while (a && b)` for search loops; check that
  `make compare` printed OK (a link error leaves the old ROM and `first_diff.py` says "no difference").
- Deferred: `sub_0805C878` (16-bit subtraction with operand copies and an unfolded `+ 0xFFF8`).
- fs_game: 92 left in asm (28 deferred); all code: 5,981 asm files.

## Step 13: the small fs_game functions (2026-11-17)

- 22 more fs_game functions matched with `tools/o0_draft.py` drafts, including several that had been
  deferred before. fs_game: 42 left in asm (6 of them deferred, below), all code: 5,931 asm files.
- What made the deferred ones match:
  - A `copy; add #N` address (`add r3, r1, #0; add r1, #96`) is a real struct member, not pointer
    arithmetic; the same function written with a cast pointer (`((u16 *)&this->unk60)[i]`) doesn't
    match. Small overlay structs in `fs_game.c` stand in for fields an entity kind keeps at an offset
    that `struct Entity` types differently (`EntityU16x12`, `Struct02000010Bits`, `Hitbox`).
  - `(x ^ 1) & 1` after a narrowed call result is `!(x & 1)` (sub_0804E394).
  - A chained store with no `bic #0` (the masked value of the inner assignment) means the fields are
    signed: `Struct03000488`'s scales are `s16 : 16` (sub_0805C1F4).
  - `i++` takes one dead address computation more than `i = i + 1` (sub_08054A38).
  - `x / 2` and `x >> 1` differ in register use for a u8 bitfield (sub_08063E88).
  - The constant- and index-first order of `+` decides `adds r0, r0, r1` vs `adds r0, r1, r0`; integer
    arithmetic (`idx * 32 + (u32)base`) was the only form that gave the original's (sub_0803D770).
  - Dead code after an early `return;` is still emitted at -O0 (sub_08062CB8).
  - `sub_08003184` is a second entry point inside hand-written `sub_08003170`; it is exported with
    `.global` so C can call it.
- Still deferred (notes in the session scratchpad):
  - `sub_0803D134`, `sub_0806041C`: `x - (y + C)` / `d - (x - 1)`. gcc's front end folds the constant
    out (`(x - C) - y`), the original keeps it inside. A `(u16)` cast stops the fold but adds a narrowing;
    a statement expression `({ y + 16; })` stops it and leaves only a register choice different. The
    original source must have had some other form.
  - `sub_0803A20C`: the music selection; `unk26 != (u16)song` loads in a different order.
  - `sub_08037574`, `sub_0805C878`, `sub_08059BD0` as before.
- Mistake caught: one commit went in with a mismatching ROM, because the check `grep -E "OK|did NOT"`
  succeeds on both. It was amended at once; the check is now `grep -q "zeldaalttp.gba: OK"`.

## Step 14: separating Four Swords code from A Link to the Past code (2026-11-17)

- `reach.py --classify FILE` walks the call graph from boot twice, once with the A Link to the Past mode
  handler cut (mode 13, `0x0800B69C`) and once with the Four Swords one (mode 9, `0x0802E764`; mode table
  `0x0842731C` as documented by FourSwordsRecomp), and labels each function fs / shared / lttp /
  unreached, plus whether a coverage run executed it.
- First result: 5,689 shared, 2 Four Swords only. The walk follows every pointer-like word in data, and
  the data is still unlabelled `.INCBIN` blobs (up to 1 MB) where graphics and sound bytes happen to look
  like pointers (`AgbMain` reached the A Link to the Past sprite code through a tilemap). Rules on blob
  size or neighbouring words also dropped real edges; reverted.
- `tools/lz77_scan.py`: 2,085 LZ77 streams (2.8 MB, compressed graphics), skipped by `reach.py --packed`.
- `mgba_run --loads FILE`: logs BIOS copies/decompression (swi 0x0B, 0x0C, 0x11-0x15) and DMA from ROM
  data, copies from RAM to palette/VRAM/OAM, Thumb CPU loads from ROM data, and a bitmap of RAM words read
  by 32-bit loads. Replay of session 1 with it: same coverage and same final screen as without.
  - DMA first logged nothing: mGBA starts and ends an immediate DMA within one step, so the enable bit is
    never seen; a new transfer is detected by its registers changing. The game moves no graphics by DMA
    (only sound FIFO and EEPROM); it uses CpuFastSet, also from RAM buffers.
- `tools/load_ranges.py`: ROM ranges with exact bounds, kept only when the data goes to palette/VRAM/OAM,
  to a RAM buffer later sent there, or to RAM that no 32-bit load reads (the tilemap behind the false
  link: CpuSet into a RAM map buffer read as halfwords). No CPU load reads inside any gfx range.
  288 ranges, 243 KB.
- Result with both lists excluded: shared 3,472, A Link to the Past only 4,291 (`rom3c`, `rom3b`, `rom4`,
  most of `rom3a`, the `lttp/sprite*` files, `hud`, `interface`; none executed in the Four Swords
  session). Functions executed but not reachable stay at the LZ77-only count, so no real edge was lost.
- Next false link: sound samples (signed 8-bit PCM in `0x083C3BBC`, read by the ARM mixer in IWRAM,
  which `--loads` doesn't decode) still link the sound driver to A Link to the Past code and keep
  fs_game reachable with the Four Swords handler cut. Fix: sample ranges from the m4a voice groups, or
  decode ARM-mode loads.
- Known bug: `mgba_run --shot` with a missing `--out` directory segfaults at the end of the run.
- `tools/m4a_samples.py`: sample ranges from the m4a instrument tables. The song table is at
  `0x083C3E34` (466 entries, some empty songs with 0 tracks), found by shape; `0x083C28FC`, the first
  guess, is the driver's command jump table. 11 voicegroups (key split and rhythm followed), 49 samples,
  333 KB, no overlaps. The only 32-bit CPU reads inside them are the driver reading the PCM header's
  frequency and copying wave-memory instruments to the sound hardware, so the PCM ranges start after the
  16-byte header.
- With LZ77 streams, loaded graphics and samples excluded: shared 2,943, A Link to the Past only 4,820,
  executed but not reachable still 67. `rom3.o` shared fell from 543 to 72. What still joins the games
  is real: `interrupt_main -> DoObjectEntity ->` the object handler table `0x0813F998`, which holds both
  games' entities. Separating those needs which object types Four Swords creates (coverage, or the
  types passed to CreateObject from Four Swords code).
- Object subtypes (2026-11-17): `reach.py --cut` now also takes data objects. Cutting the object handler
  table `0x0813F998` (108 entries, indexed by Entity.subtype from `DoObjectEntity`) drops 627 functions
  from the Four Swords walk; 36 subtypes ran in session 1.
  - `tools/object_subtypes.py`: subtypes created by code, statically: constant r0 at calls to the
    creators `sub_0804C8A8`/`sub_0804C938` (51 subtypes, 4 calls non-constant), the spawn lists given to
    `sub_0804C808` (6 constant lists), `sub_0804CCE4` (always 93), the drop tables read by `sub_08013EC0`
    (`0x084299B4`) and `sub_080142F4` (`0x08429A00`), direct stores in C. 55 subtypes in all.
  - `mgba_run --loads` also logs each entity registered by `sub_08012728` (type, subtype, caller). 18 of
    the 36 subtypes that ran aren't in the static list: 15 come from the room object loader
    (`sub_0800A148`/`sub_0800A1A8`: 8-byte records, halfword 0 = subtype bits 0-8, type bits 9-12,
    position mode bits 13-15; halfword 1 = form, parameter; then x, y; lists end with 0xFFFF; walked by
    `sub_08013C8C`, 17 call sites), 3 from `sub_08014958`/`sub_08015888`/`sub_08015AC4`/not registered.
  - The room lists hang off per-room pointers at `0x02016330[room]`, filled by the room loader; the area
    table `0x0842AD18` -> header +20 holds only room 0's layer table (12 lists, 2 subtypes). Finding lists
    by shape alone is useless (1,903 "lists" even with subtype < 108). Not applied to reach.py yet: an
    incomplete subtype list would drop objects of stages not yet recorded.
- Room lists found (2026-11-17): `sub_080131FC` fills `0x02016330[room]` from room pools
  `0x0842B8CC[area]` (counts `0x0842B8DC`; 216 rooms, entries {descriptor, flags}, descriptor +4 = layer
  table), `sub_080133D0` from special pools `0x0842B8A8[6]` (counts `0x0842B8C0`, header +20), plus
  `0x0842AD08[0..3]` and the area headers. Objects are layers 0 and 1 (`sub_08012F84(room, layer)`
  callers); layer 3 is another format, layer 7 code. Also: tile objects from `0x081380F8`/`0x0813821E`
  (`sub_08015AC4`, {key, type, subtype, ?}), asm that stores type 6 then a constant subtype
  (`sub_08015888`). `object_subtypes.py` now finds 97 of the 108 subtypes; of the 36 that ran only 42 is
  missing (logged by `mgba_run` as `morph 0 -> 42`: created without `sub_08012728`, source not found).
- `reach.py --objects FILE`: an object table entry is followed only when a reachable function creates
  its subtype or its handler ran. Effect: Four Swords walk 2,945 -> 2,910 functions (1,780 still asm),
  executed-but-unreachable unchanged at 67. Nearly the whole object table is Four Swords code, so the
  "shared" class is in practice "needed by Four Swords": the A Link to the Past walk reaches it only
  because the entity update runs from the interrupt handler in every mode.
- Work list for the port: the Four Swords walk (2,910 functions, 1,780 in asm) plus anything a coverage
  run executes; the 4,820 "lttp" functions (3,930 in asm) can wait.
- `tools/classify.sh OUT REC_DIR...` rebuilds everything from the build and local recordings (replays with
  `--coverage --loads`, LZ77 streams, loaded graphics, m4a samples, object subtypes) and runs
  `reach.py --classify`; result committed as `docs/function_classes.txt` (address, name, object, size,
  class, executed, in asm). 2.5 minutes for session 1, same numbers as by hand. A replay has to run as
  long as the session, not to its last key change (session 1: 44,522 frames, last input 43,996), so
  `mgba_run --play` now writes `DIR/frames` and classify.sh reads it.
- Cross-check against FourSwordsRecomp's hand-checked jump tables (57) and data-pointer functions
  (1,354): 1,769 of our functions; 598 shared, 1 fs, 1,144 lttp (the recomp covers the whole ROM),
  26 unreached. The 26 are all handlers of the 10 object subtypes nothing creates and that never ran
  (21, 26, 27, 43, 44, 62, 63, 71, 79, 106) and three sub-state tables of those handlers: no
  contradiction.

## Step 15: the executed -O2 functions Four Swords needs (2026-11-17)

- Work queue from `docs/function_classes.txt`: Four Swords-needed functions still in asm that ran, split
  into compiled code, hand-written asm and the m4a driver. Hand-written: no `bx` return, or `pop {..pc}`,
  `mov pc, lr`, `.arm` (agbcc with `-mthumb-interwork` always returns through `bx`). Needed asm: 1,413
  compiled (296 executed), 308 hand-written (210 executed: matching C impossible; plain C for the port
  later), 61 m4a (from pret's C later).
- 78 of the 296 executed compiled functions matched in batches of 10-13 (`o0_draft.py` gives a rough
  shape for -O2 too; the registers it can't name are usually obvious). Per-function check after a batch:
  compare each function by symbol against the original (later code shifts while a batch is wrong); a
  difference only in the literal pool is from another function's size.
- -O2 lessons:
  - Block order follows the source for `if (c) return X; return Y;`, not for `c ? X : Y` or
    `if/else`: when the branch is inverted, swap which case returns first.
  - A loop with no initial bound check is `do ... while`.
  - Scheduling a store's constant before an earlier store means the compiler knew they don't alias:
    two struct fields, not two indexes of one `u8 *` (sub_0800E39C).
  - `p--` after `p = table[i]` vs `p = table[i] - 1` changes register use (sub_0802C23C).
  - A caller that passes an argument unconverted had a different prototype: alias the function in the
    ldscript (`sub_08012F84_u32`, like `CreateObject`).
  - Second entry points into hand-written code (`sub_08003F1C`, after a 0x40-byte table that starts
    `sub_08003EDC`) get a `.global` label.
- Structs found: the text reader `Struct0800EE2C` (rom_0800D4F0; a pointer stack at 0x20, 8-byte entries
  at 0xD8), `Struct0202A770`, `Struct0202E110`, `Struct02002440`, `gEntityLinks` (8 list heads),
  `Struct03000450` bytes 4-8 and 0x16.
- Deferred: sub_08013D20 (narrowing before a struct copy), sub_0801620C (signed range test kept on a
  `u8`), sub_08012410, sub_08012B04, sub_0802C148, sub_08013C50 (not tried).

## Step 16: more -O2 functions, with the matching-decomp skill's tips (2026-11-17)

- Read two outside guides (kept locally in `reference/`, not committed): the gba-matching-decomp skill
  repo (agbcc tips by ID) and an article on setting up a GBA decomp project. Useful rules from them:
  matches must come from plausible source (no compiler forks, register pins or similar tricks); flags
  that only add output, like agbcc's RTL dumps, are fair for register-choice cases.
- The Makefile already rebuilds C objects when any header changes (step 6), so nothing to add there.
- 26 more functions matched (5,804 asm files left). Forms that fixed a mismatch:
  - sub_0801620C: a signed `0..2` range check on a byte that the compiler kept as two compares: two
    separate early returns on an `s32` local (`if (n < 0) return; if (n > 2) return;`). The skill's
    `switch` tip still folded it to one unsigned compare.
  - sub_08012410, sub_0802C148: an early return before the loop / a `do ... while` outer loop.
  - sub_0800C658: index the checksum loop (`((u16 *)p)[i]`); a walking pointer reloads the global.
  - sub_0800E5EC: a fall-through switch; the fill loop's constant in a local before the pointer setup.
  - sub_08013A10: the end bound is `base + 48` records; `gUnknown_0201EFF0` is the same address under
    another name.
  - sub_0802B0F8: a decrement of a `u16 :16` bitfield adds a 0xFFFF mask; a plain `u16` cast store
    matches (a plain union member did not).
  - sub_080144A0: store through the just-assigned globals rather than a local pointer.
  - sub_0800EE50: `s32` bank (signed range compare from the switch), `(u8)c` for the glyph index.
  - sub_0802CEC4: repeat the field read in the condition instead of a local.
- Prototype fixes: `sub_080144F0` takes a u16 first argument (callers pass 310). `Struct0800EE2C.unk3` is
  the text column.
- Deferred, with what was tried (scratchpad notes): sub_0806041C and sub_0803D134 (`x - (s + 16)` folded;
  at -O0 a temporary would need a stack slot the original doesn't have), sub_08013C50, sub_0802614C,
  sub_0802D228, sub_0802D190, sub_0800E63C, and the earlier register-choice ones.

## Step 17: decomp-permuter (2026-11-17)

- Set up `decomp-permuter` (simonlindholm, MIT, from GitHub; it bundles its own pycparser fork and only
  needs `toml`, also cloned from GitHub into `reference/`). `tools/permuter_setup.py FUNC draft.c OUTDIR`
  builds a permuter directory for one function: the file's C with the draft in place of the function's
  asm include (other asm includes dropped), preprocessed; the original asm assembled alone as the target;
  a compile script with the file's flags (-O2 or -O0 for fs_game, `-fprologue-bugfix` per the Makefile).
- 37 more functions matched (5,767 asm files left). The permuter's zero-score sources are rarely plausible
  C (an extra variable holding a table or a constant, `if (1)`, `r = x != 0`), so they are not committed
  as they are. They point at the expression that sets the registers, and a plausible form follows:
  - `u8` casts on a table of `u16` pairs (sub_0803472C), `<< 2` instead of `* 4` (sub_0801DEC0).
  - The `if`/`else` branches swapped (sub_08016EF0, sub_0801E7A0).
  - A struct view (`((struct View *)&g)->field`) where the ROM keeps the base address in a register and
    adds the offset; an array index or a field of the global itself folds base+offset into the pool word
    (sub_0802C710, sub_0800E63C).
  - `u32` counters assigned back to a `u8` field (sub_0801E7A0).
- Other forms: `b = ...` inside the first expression to order loads (sub_080260E4), separate statements
  for two stores of one constant (sub_0803008C), `if (a != X && ...) {...; return 16;} return 0;`
  (sub_080269F8), and an ldscript-alias prototype for a wider argument (`sub_08012F84_u32`, sub_08026ACC).
- Prototype and struct fixes: `sub_08009664` returns u16, `sub_0800EB50` takes a u32, `sub_08013C8C` takes
  a `u16 *`, the 4th argument of `sub_08013C8C` from sub_0803472C is `unk52`; Struct0202A5E0 (`gTextbox`)
  `unk2_6`, `unk10C`, `unk10D`; Struct03000450 `unk2A`; Struct03006C80 `unk49`, `unk4B`; Struct0202A770
  `unk58` (a 12-byte record, copied to `unk5C`); Struct0202A580 `unk8` is a u16; the link state
  `gUnknown_02030790` (rom2.c) with its packet pointers.
- Process: one commit was made after a failed compare because `| tail -1` hid make's status; the gate is
  `grep -q "zeldaalttp.gba: OK"` again and the commit was amended. The scratchpad `unplace.py` once
  deleted asm include lines while removing a draft's declarations; the compare caught it before a commit.
- Deferred with permuter scores in the scratchpad notes: ~30 functions, mostly register choice.

## Step 18: functionally equivalent C is enough (2026-11-17)

- The user's goal for the port is functionally equivalent C; byte-matching was costing most of the time
  (~10 functions/hour, mostly on register and instruction-order near-misses). New rule (also in
  CLAUDE.md): one or two quick tries for a match, otherwise commit the C under `#ifdef NONMATCHING` with the
  original asm include in the `#else`. `make compare` stays the regression check for the matching ROM.
- `make NONMATCHING=1` builds the equivalent C into `zeldaalttp_nm.gba` (it has to compile and link). It
  won't run correctly yet: much of the remaining asm calls absolute addresses, which shift once a C function
  has a different size. Behaviour checks for NONMATCHING code come with the port harness (same inputs, RAM
  compared against mGBA). Old upstream LttP drafts that no longer compiled are guarded by
  `NONMATCHING_LTTP` instead.
- `tools/place_nonmatching.py DRAFT.c...` places drafts this way. All 76 earlier near-miss drafts went in,
  then new functions at about one try each (~82 NONMATCHING functions now, plus new true matches like
  sub_0802CD3C and sub_0800EC08).
- Checks found two real bugs in drafts: argument order in a call that had no prototype (sub_0800E78C to
  sub_0800E80C), and a missing third argument (sub_0802C070 to sub_0802C1C0). Implicit declarations hide
  these, so calls from NONMATCHING code get prototypes and are checked against the asm's registers.
- The permuter queues were stopped: with equivalent C as the goal they no longer pay.

## Step 19: making the NONMATCHING build run, and checking it call by call (2026-11-17)

- A NONMATCHING ROM built, but showed a blank screen: once C changes a function's size, everything
  after it moves, and the remaining asm and data pointed at the old addresses.
  - `tools/symbolize_asm.py`: absolute ROM addresses in branches and pool words of the asm (~1,900) become
    symbol+offset from the matching ELF. A `.4byte` against a Thumb function symbol gets bit 0 set by the
    linker, so even words use plain labels (local `_0801...` labels only in their own file, an extra
    `sub_0812CC58_addr` label where needed; a label right after `THUMB_FUNC_START` becomes the function
    symbol because of `.thumb_func`, so it goes after the function's own label).
  - `tools/split_incbin_ptrs.py`: the data `.INCBIN` slices hold ~5,800 Thumb function pointers (handler
    tables); each word equal to a function's address + 1 becomes `.4byte name`.
  - `ldscript_nm.txt` (generated for NONMATCHING builds): `.rodata` fixed at its original address
    (0x08137B04, data blobs point into it) and libgcc's soft float moved after it for slack.
  - `make compare` stays OK after each step (the symbols resolve to the same addresses).
- Result: the NONMATCHING ROM boots and plays. Screens match the original at the title screen, but in Four
  Swords differ by a few pixels after some seconds even when the only change is a function that never runs:
  moved code changes cycle timing, and with two linked GBAs and timer-based randomness the games diverge.
  So whole-game comparison can't validate NONMATCHING C.
- Per-function check instead: `mgba_run --replay ROM MAP TRACE.gz...` loads each call recorded by
  `mgba_run --trace` on the original ROM (registers and all memory at entry and at return) into the
  NONMATCHING ROM, maps function pointers in RAM to the moved code, runs the function at its new address
  with IRQs masked until it returns, and compares r0, r4-r11, sp and RAM/VRAM/OAM/palette (I/O and the
  callee's stack excluded). `tools/check_nonmatching.sh OUT tools/fs_walk.inputs 3921` does all of it.
- First run: 179 calls of 63 functions on the Four Swords walk: 166 identical; the rest are a void
  function's r0, a link function that reads SIO registers (I/O isn't restored), and top-level loops that
  read timers. No difference in the NONMATCHING functions themselves.
- `make NONMATCHING=1 NONMATCHING_EXCLUDE="src/x.c ..."` builds all NONMATCHING C but those files' (bisecting).

## Step 20: more NONMATCHING C, and keeping .rodata fixed (2026-11-17)

Added as NONMATCHING C: the player bookkeeping sub_0803E114, the moving platforms sub_08028200 and sub_080272D0
(the 8-way one steps one or two axes through a shared helper), the stage clear sequence sub_08038E44, the held
item sub_08040074, the multi-player block push sub_08014958, the 3-row tile blocks sub_08028CD0/sub_080291F8 and
the door tiles sub_08050444/sub_08050B50 (two sets of near-identical unrolled code each, so each pair shares one
table-driven helper).

What went wrong:
- `make NONMATCHING=1 objects | grep error` missed "undeclared" and "conflicting types" messages. Check make's
  exit status instead.
- The replay check then showed 21 new failures in functions that had passed. In the NONMATCHING build
  file_select.o's .rodata was 16 bytes larger: sub_080272D0's static table of function pointers. That shifted all
  the fixed data after it. Static tables in NONMATCHING C now carry `NM_RODATA` (include/global.h), which puts
  them in `.rodata.nm`. The generated ldscript_nm.txt links that section after .rodata, next to the soft-float
  code. tools/check_nonmatching.sh now stops when the two builds' .rodata sizes differ.

State: 119 NONMATCHING functions. The fs_walk replay check gives 155 ok, 5 fail (the known I/O read and void
return cases).

## Step 21: translating the long tail mechanically (2026-11-18)

The user chose machine translation for what remains, with hand-written C kept for code the port has to change.
`tools/asm2c.py` turns each agbcc Thumb function into C:
- registers are `u32` locals;
- N/Z/C/V are computed only where a later branch reads them;
- the stack is a local array laid out like the original frame, with incoming stack arguments copied in;
- memory goes through the `R8`…`W32` macros in `include/auto.h`, so the port can remap addresses;
- jump tables become `switch`;
- calls use the C ABI (r0-r3, plus the first stack words for callees with more than 4 arguments).

Nothing in `src/` changes. In `make NONMATCHING=1 AUTO_C=1` each object's compiler output is scanned for the
asm includes still in it. Those are translated into `src/auto/NAME.c` (generated, ignored by git) and compiled
into section `.text.auto`, which is linked at 0x08800000. The remaining asm keeps its relative layout.
`AUTO_C_FILES` and `AUTO_C_SKIP` limit the translation, for bisecting.

What broke, and the rule each problem added (asm2c's `pinned_functions`, which keeps functions as asm):
- Short branches from kept asm into translated functions went out of range: branch targets stay asm, and the
  translated code moved out of `.text`.
- Calls and branches into the middle of a function, and functions split over two files or running off their end.
- Hand-written asm: unified-syntax mnemonics, lowercase macros, raw `.byte` code reached by control flow (which
  the first version silently translated as empty functions), and pops below the entry stack pointer.
- Code outside the C calling convention: inputs in r4/r5 (the sound engine), and callers that keep using r1-r3 or
  r12 after a call, e.g. `mov r12, lr; bl X; bx r12`.
- Layout-bound code:
  - hard-coded `.4byte 0x0800xxxx` addresses into rom1, which keep all of rom1 as asm;
  - `label+offset` pointers such as `_0800C4E4+0x305` (a function pointer to sub_0800C7E8);
  - raw `ldr rX, [pc, #N]` reads.
- The sound engine's command table mixes hand-written and compiled handlers, so the whole table stays asm.
- The worst bug: depth analysis didn't follow jump tables, so every switch lost its case bodies. Code that no
  path reaches now fails the function instead of being dropped.

Checking:
- `tools/check_nonmatching.sh` takes `AUTO_C=1` and `TRACE_MAX`.
- `mgba_run --replay` counts code at 0x08800000+ as code addresses, and skips r0 when it equals the return
  address (the `pop {r0}; bx r0` of a void function).
- Final run: 604 ok, 14 fail. The fails are the EEPROM save functions (EEPROM state isn't restored) and the
  2 known I/O cases.

Linked whole-game screenshots don't work as a check here:
- The untranslated NONMATCHING build already drifts from the original by frame 2000.
- Subsets of the translation give results that aren't monotonic (A+B fails, a superset of A+B passes).
- That is timing between the two linked GBAs, the same limit noted in step 19.

State: 5,102 of 5,753 asm functions translate; 651 stay asm (listed in the planning doc).

## Step 22: global-state translation for the asm asm2c can't take (2026-11-18)

The user chose to write our own recompiler-style mode instead of copying FourSwordsRecomp's code
(PolyForm Noncommercial). `tools/gstate2c.py` plus `include/gstate.h`:
- **Renamed copies.** Every function asm2c refuses stays assembled as a copy, `src/auto/gstate/NAME.inc`, with global-state
  names renamed `NAME__asm` and a `NAME__base` label. Layout, pools, embedded tables and hard-coded
  addresses all stay valid; rom1 stays at its original address.
- **Translation from machine code.** gstate2c decodes the Thumb code of the assembled copies (its own decoder,
  so raw `.byte` code decodes too) and writes `void gs_NAME(u32 entry)`. That code runs on `gCpu`, the
  registers and flags at 0x0203C000. Registers are locals synced around calls; sp always lives in gCpu.
- **Calls and returns.** lr holds real return addresses. A return sets `gCpu.pc`, and each caller frame checks
  it, so code that returns past its caller unwinds right. Jumps elsewhere go through `gstate_run`: a binary search
  of two address-sorted tables (copy entries, and wrappers), otherwise a C call.
- **Entry stubs.** `NAME` is a register-transparent asm stub. Real r0-r11 go into gCpu, and the global-state code's
  r0-r11 come back. gCpu is saved around the call (interrupts), and a trampoline runs on until the magic
  return address comes back.
- **Natives.** ARM code, and functions that don't decode or jump into code copied to RAM (the m4a mixer at
  0x03006D18), run natively under their own name.

Bugs found by the replay check, roughly in order:
- relocated `b`/`bcc` to symbols (a self-loop);
- code running off its end;
- the stack pointer published late, so wrappers overwrote saved lr (found by ring-tracing play_sound);
- local `bl` calls to helpers (m4a's `call_r3`);
- raw code pointers inside rom1's `.byte` data;
- `bx` to ARM;
- duplicate table entries at a function's end (endless recursion).

The replay also needed fixes:
- a privilege-mode reset per call, because one hang in the BIOS cascaded into later calls;
- skipping the global-state state area;
- a 1024-entry ring trace of global-state entries and `gstate_run` targets (`GSTATE_RING=1 mgba_run --replay ...`).

State. Of the 5,753 asm functions:
- 5,010 C-ABI C;
- 603 global-state C;
- 112 NONMATCHING C;
- 28 native.

Replay: 1,325 ok, 24 fail. The fails are the sound engine's player chain (sub_08134074 recursing through its
callbacks; the PS2 audio layer replaces it), EEPROM, and the 2 known I/O cases.

## Step 23: the Four Swords level format, and a room dump tool (2026-11-23)

Groundwork for bringing the Anniversary Edition's new levels to the port: document how Four Swords stores its
levels, using the GBA data, before comparing with the DSi files (the DSi ROM lives in `reference/dsi/`, never
committed).

- Found the loaders from a session 1 replay with `mgba_run --loads`, grouped by calling function: the BIOS
  decompressions from the map-data blob come from `sub_0801484C`, the same loader as Minish Cap's
  `LoadMapData` (12-byte MapDataDefinition records: source offset from `gUnknown_0854F7E8` with bit 31 =
  more, destination, size with bit 31 = LZ77; destination 0 = palette group). The blob starts where the DSi
  `zelmap.bin` matches the GBA ROM.
- Levels: a stage descriptor (pools `gUnknown_0842B8A8[6]`, counts `gUnknown_0842B8C0`, 146 stages) gives
  the stage map index (`gUnknown_08146090`, 63x63 metatiles, two layers), the tileset (`gUnknown_08146078`, 6),
  the slot count and slot positions, the four players' start points and the object-layer table. Each slot
  gets a random sub-room (`sub_08013120`, pools `gUnknown_0842B8CC[4]`, 216 sub-rooms: map index into
  `gUnknown_0814627C`, pixel size `gUnknown_081465E0`), stamped into the map by `sub_08015FE4`. Tilesets
  load as in Minish Cap: tiles to VRAM 0x06000000/0x06004000, metatile tables to +0x7004 and types to +0x5004 of
  the two layer buffers (0x0201F020 top, 0x0200B320 bottom), plus a palette group.
- `tools/fs_rooms.py` lists every stage and sub-room and with `--png DIR` renders each stage map (all 146
  render correctly). Slots are left unfilled: which room pool fills which stage pool isn't known yet (6 against
  4); an attempt that stamped pool 0's rooms everywhere drew the wrong rooms.
- Next: the slot-to-pool mapping and rendering sub-rooms, then run the same decoding over the DSi files.
- Slot mapping (same day): stage pools 4 and 5 have no slots, so a stage's sub-rooms come from the room pool
  with its own number (0-3, `gUnknown_03006C80.unk1` indexes both). Pool flags bits 30-31 are the variant
  (`sub_080131C8`); sub-rooms only use 0-2, matching the three key levels. `--png` now stamps one valid pick per
  slot (same pool, same variant), and the rooms fit their stages.
- DSi comparison: `tools/dsi_zelmap.py` reads `zelmap.bin` (NDS file 24: {offset, size | bit 31 = LZ type
  0x11} index, 779 entries) and matches each decompressed entry against every GBA map-data record. 578 are
  byte-identical to GBA data (379 sub-room layers, 196 stage layers, 3 tileset parts). Of the 201 others:
  all 55 sub-room layers are edits of GBA rooms (52 at 90%+ equal metatiles); the stage layers are stored as
  (top, bottom) pairs in GBA stage order, and after GBA stage 122 come 18 new pairs: the new levels (DSi
  stages 123-140); the rest of the new entries are tile graphics and metatile tables, i.e. new tilesets.
- Rendering the new stages with GBA tilesets 0-3 gives level-shaped layouts with the wrong graphics: they use
  new DSi tilesets. Which zelmap entries form each DSi tileset (and which tileset each stage uses) is in the
  DSi code's own tables, the next thing to find (ARM9, by searching for entry-index lists).
- DSi descriptors: the DSi ARM9 binary keeps the GBA stage-descriptor format with relocated pointers (145 of
  the 146 GBA descriptors found verbatim). The 18 new stages have descriptors in a pool at 0x02103DD4 (entries
  {descriptor, flags}), map indices 123-140, using new tilesets 6-14 (123-131: tilesets 6/7/8, three stages
  each; 132-137: 11/12/13; 138-140: 14). Sub-room descriptors (u16 map, u8 key, pointer) also sit in the ARM9
  around 0x02104B30-0x0210F930. Still to find: the DSi tileset table (how tilesets 6-14 name their zelmap
  entries), then render the new stages with their own graphics.
- DSi tileset table: 0x020D70F0, 15 pointers (tilesets 0-14; 3 and 5 share a list, as on the GBA), followed
  by a 15-entry animation table at 0x020D712C. Each list is 12-byte records {u32 zelmap entry A | bit 31 = more,
  u32 destination, u32 entry B}, B = A + 1 so far; destination 0 = palette group A. Tileset 1 (0x020D7168):
  A = 0x1A..0x24 step 2 to 0x06008000, 0x0600C000 (DS BG VRAM), 0x0215FF84, 0x0216AF88, 0x0215DF84, 0x02168F88,
  palette 0x18. Stage maps are zelmap entries 64 + 2m (top) and 65 + 2m (bottom).
- Not solved: what A and B each hold. The entries don't line up with the GBA tileset parts (similarity
  0.01-0.3); several are identity tables (u16 0, 1, 2, ...) and the 0x8000-byte ones are larger than any GBA
  metatile table, so the DSi engine converts or re-lays out tiles and metatiles. Reading the DSi loader code
  (Ghidra/melonDS; it's the code that walks these records) is the next step, not more byte matching.
- DSi loader read (objdump on the extracted ARM9, `reference/dsi/extract/arm9.bin`; Ghidra wasn't needed):
  - 0x02056F80.. is the DSi `sub_08015DD8` (area setup). It centres the camera on 128/96 (half of 256x192)
    where the GBA used 120/80: the resolution change in one place. It calls the loader `0x02021EC4` (DSi
    `sub_0801484C`) with the tileset list from 0x020D70F0.
  - The loader fetches word A (offset) and word B (size | bit 31 = LZ) of zelmap.bin's index: A and B are
    the two halves of one index pair, so the entry is A / 2 (my earlier "B = A + 1" was this). DSi tileset 1
    is entries 13-18 and matches GBA tileset 1 (graphics identical, metatiles 90%+); destinations keep the GBA
    layer layout (types +0x5004, metatiles +0x7004 of 0x02158F80 / 0x02163F84), BG characters at 0x06008000.
  - Palettes: DSi `load_palette_from_gfx_group` at 0x02029B38, groups at 0x021039B8, records {u16: low byte =
    zeldat.bin entry (NDS file 20), high byte = offset / 16; u8 palette; u8 count | more}.
  - Stage maps: table at 0x020D7660 (DSi `gUnknown_08146090`), indexed by descriptor [0]; layers to 0x02138780
    (top) and 0x0213A780 (bottom).
- `tools/dsi_zelmap.py --png DIR` now renders the 18 new stages from their own descriptors with their DSi
  tilesets and palettes; all 18 come out clean. Tilesets 11, 13 and 14 are recolours of GBA tilesets 1, 3, 0
  (new palette groups), 12 pairs new graphics with tileset 2's metatiles, 6-10 are new.
- Next for the port's level work: the new stages' object layers (descriptor +20) and sub-room pools, which
  use the same formats as the GBA, and any new object/enemy types they reference.

## Step 24: the PS2 build boots and runs the main loop (2026-11-23)

Milestones 1 and 2 of the PS2 port: everything compiles and links into one EE ELF (`make -f Makefile.ps2 elf`,
after `make NONMATCHING=1 AUTO_C=1 objects`), and it boots in PCSX2 and runs the game's main loop (1,200+ frames,
no crash; no rendering yet).

- **Compile.** Hand-written C through `tools/ps2/struct_align.py` (agbcc pads and aligns every non-packed struct
  and union to 4 bytes; all 78 header struct sizes now match agbcc's), with ARM-only asm removed and GCC 2.95
  cast-as-lvalues rewritten. The 16 naked-asm functions became `asm/non_matching` includes (matching unchanged),
  so `asm2c` translates them. `gstate2c.py` writes a PS2 file next to each global-state file: the copies as one
  contiguous data blob per object with relocated literal words (code reads neighbouring functions' literal pools),
  C entry functions with the 8-argument convention, BIOS calls through `ps2_swi`.
- **gstate2c fix found on the way:** Thumb labels inside a copy ended it, so their code was never translated (the
  ARM build ran it natively); they are now entries. The first attempt treated function names of grouped copies as
  inner labels and produced a 147 MB rom1 file; agbcc -O2 on it was OOM-killed at 5.4 GB and took the IDE down.
  Safeguards since: generated global-state C compiles at -O0, compiles run under `ulimit -v`, long builds run in
  `systemd-run --user --scope -p MemoryMax=6G` (which then caught asm2c at 6 GB with `-j2`; `-j1` fits).
- **Link** (`src/ps2/ps2.ld`): the ROM data objects at their GBA addresses with physical load addresses at
  0x01000000 (`tools/ps2/fix_elf.py` moves the segment to physical for loaders), the ROM's code area from
  baserom.gba, GBA RAM symbols as absolute addresses (`tools/ps2/gba_syms.py`).
- **Runtime** (`src/ps2`): TLB entries map 0x02/03/04/05/06/07/08/0D000000 onto the top 16 MB of PS2 RAM
  (PCSX2's kernel refuses `PutTLBEntry` with -1; its unused entries 39-47 work with `_SetTLBEntry`); BIOS calls in C;
  C ports of the ARM routines the game runs from IWRAM (UpdateAllEntities, sub_080007C4, sub_080008A8,
  sub_08008FA4) and of two Thumb oddities in rom1's code area; `ICALL()` resolves indirect calls to GBA addresses.
- **I/O side effects:** a read-only I/O mapping that traps stores was tried first; PCSX2 raises no TLB-modified
  exception, so stores went through silently. Instead translated code's R*/W* macros send I/O addresses to
  `src/ps2/io.c` (DMA runs in software, IF write-1-to-clear), and hand C's `DmaSet` polls it.
- **Debugging aids:** a VBlank-interrupt watchdog prints the frame count and the last functions entered (the
  global-state trace ring, now also fed by translated C-convention functions on the PS2) once a second over SIO.
  Hangs found with it: m4a waiting for VCOUNT 159 (VCOUNT now alternates 159/160), a DMA3 wait, EEPROM polling
  (the EEPROM window is mapped to all ones; no saves yet).
- Next: rendering (mGBA's software renderer, MPL-2.0) and vsync pacing, input.

## Step 25: graphics, input, and the file select screen on the PS2 (2026-11-23)

- **Rendering:** mGBA 0.10.5's software renderer, vendored in `src/ps2/mgba` (MPL-2.0, with its LICENSE and a
  README naming the commit; 51 files: the renderer and the headers it includes; a handful of mGBA functions it calls
  are stubbed in `src/ps2/mgba_stubs.c`). `src/ps2/video.c` hands it the I/O registers, palette and OAM each frame
  (VRAM it reads directly from the mapped GBA video memory), draws 160 lines into a 256-wide buffer (mGBA's 32-bit
  colour is the GS's CT32 layout) and shows it with gsKit, waiting for vsync. Frames 60/600/900/1500 are written to
  `host:` as PPM, to compare with `tools/mgba_run --shot` without a window.
- **Bugs found on the way to the logo and title:**
  - KEYINPUT read 0 (active low: every button held, including the reset combo) and the game reset every frame.
  - `sub_0800D87C` is `void` but called through an `int` table in a `while` loop; on ARM r0 happened to be 0, on
    MIPS v0 held garbage. It returns 0 now (matching unchanged).
  - The global-state tables: GCC aligns each object's table to 8, entries were 12 bytes, so the section had gaps and
    the binary search read shifted entries. A failed lookup made `gstate_run` call the copy's data as MIPS code,
    which stopped the EE with interrupts off. Entries are 16 bytes on the PS2 now.
- **Tools that found them:** the watchdog prints the interrupted pc (COP0 EPC); hand-written C is built with
  `-finstrument-functions` into the same trace ring; a flag word (0x0203C1F0) makes all trace points print over SIO
  for a window of frames.
- **Input:** `src/ps2/input.c` reads controller 1 with libpad (XSIO2MAN/XPADMAN from rom0) into KEYINPUT each frame:
  Circle A, Cross B, L1/R1 L/R, Start, Select, D-pad or left stick.
- **State:** logo and title match mGBA's frames; the file select screen appears (files 2 and 3 "corrupted": the
  EEPROM stub reads all ones). 60+ seconds (22,000 frames) without a crash. The heartbeat line now uses tp-ps2's
  `heartbeat: vblank N frame M` format; without it `pcsx2_run.py` reported a stall after 15 real seconds that wasn't
  one.
- Not yet: saves (EEPROM), sound, HBlank-timed effects (per-scanline registers), link cable / multiplayer, and the
  ARM-side replay check after this step's translator changes.
- **Saves (same day):** `src/ps2/io.c` emulates the 64 Kbit EEPROM behind the game's DMA3 bit streams (read request
  `11`+address+`0`, 68-bit read; write `10`+address+64 bits+`0`; 6- or 14-bit addresses), in mGBA's `.sav` layout
  (8 KB, block n at n×8, bits most significant first), so mGBA saves load as they are. `src/ps2/save.c` loads
  `host:zeldaalttp.sav` at startup (missing: an erased chip, all ones) and writes it at the vblank after a write.
  With no file the game formats the save and the file select is clean; `recordings/session1/end_save0.sav` shows
  file A with its hearts and Four Swords data. shortcut: host: only; a memory card file for real hardware is next.
- **Replay check after the PS2 work:** `JOBS=1 AUTO_C=1 TRACE_MAX=6 tools/check_nonmatching.sh` (now with a `JOBS`
  setting: AUTO_C builds need one job) first gave 1,232 ok / 120 fail. Bisected: not the allocator translation,
  not gstate2c's range or inner-label changes (each switched off: still 120), the pre-session commit still gave
  1,325 / 24, commit f67c462 1,328 / 24. The cause was the memory safeguard that compiled generated global-state
  C at agbcc -O0; back at -O2 (still under `ulimit -v`): 1,328 ok / 24 fail, the same known failures as before
  (EEPROM, I/O, the four sound-path calls). Why -O0 behaves differently isn't known yet.

## Step 26: two game instances on the PS2 (2026-11-23)

Goal: two players, each with a game instance of their own, shown side by side; no link cable emulation yet (the
instances will later share game data directly, like a split-screen game).

- **Threads.** Each instance runs the game's AgbMain in an EE thread (256 KB stack, same priority as the main
  thread). Scheduling is cooperative: `ps2_vblank_wait` (VBlankIntrWait) wakes the main thread and sleeps, so
  each instance runs exactly one game frame per turn. The main loop (`src/ps2/main.c`): for each instance, swap
  its memory in, run its frame, draw its screen, read its controller port, write its save. Then present both
  screens side by side (`src/ps2/video.c`, one mGBA renderer and one texture per instance).
- **Per-instance state outside GBA memory**: EEPROM image, read address and dirty flag (`io.c`), save file
  (`host:zeldaalttp.sav`, `host:zeldaalttp_p2.sav`), pad port. The game itself keeps nothing in PS2 memory
  (checked with `nm` on the game objects: only port glue has .data/.bss).
- **Tried first: repointing the TLB entries per instance** (each instance's RAM in its own physical block,
  `_SetTLBEntry` on every switch). Instance 0 ran; instance 1 died at once in m4a sound init with the
  global-state CPU block reading zero (`gstate_run 00000000: sp 00000000`). The EWRAM mapping checked fine from
  the main thread, and a probe written from the instance thread read back. But the traces showed instance 1
  reading stale values for gCpu (0x0203C000). Cause, from PCSX2's source (`recVTLB.cpp`,
  `vtlb_DynGenWrite_Const` / `ReadNonQuad_Const`): for a constant address the EE recompiler looks up the page
  mapping at compile time and emits the host pointer. A TLB write (`COP0.cpp` `MapTLB`/`UnmapTLB`) only clears
  the recompiled code *in* the remapped pages, so code compiled while instance 0 was mapped keeps accessing
  instance 0's memory. Real hardware wouldn't have this problem, but PCSX2 is the test bench.
- **Now: one fixed mapping onto a live block, memory copied per switch** (`src/ps2/tlb.c`). `ps2_tlb_select(i)`
  copies the running instance's EWRAM, IWRAM, I/O, palette, VRAM and OAM (the used 387 KB) out to its backing
  block (0x01900000 + i MB, through kseg0), then copies instance i's in. Two switches per frame with two players.
- **Debugging aids kept**: `ps2_trace_on` (frame.c) prints every traced entry over SIO; gstate_run fails loudly
  when sp is outside EWRAM.

State: both instances boot and reach the file select in PCSX2, each with its own save. Cost: rendering two
screens takes 8.4 M EE cycles per frame (budget 4.9 M), the game and the memory switches about 2 M, so the pair
runs at 30 fps. Moving the PPU work to the GS is the next performance step.
Open: a save-dependent TLB miss in the file select (`gs_sub_08003870` reading a null pointer's fields at 0x0–0x10,
loads only). It happens with one instance too when given the second instance's save, so it isn't a multi-instance
bug. Next to fix.

## Step 27: four game instances (2026-11-23)

- `INSTANCES 4` (`src/ps2/main.c`); the screens are laid out 2x2 for 3-4 players (`ps2_video_present`).
- Players 2-4 get copies of player 1's save renamed B, C, D: `tools/ps2/fs_save_copy.py <src> <dst> <letter>`.
  It un-reverses mGBA's byte-reversed 8-byte EEPROM blocks, changes the name at 0x588 (game order) in both save
  copies (0 and 0x1000), and fixes the file-1 status checksum at 0x70. That checksum is the Minish Cap algorithm
  (tmc `CalculateChecksum`) over the status word plus the 64-byte record at 0x580. Its range was found by searching
  every range for one that matches the stored value. It's a stand-in until the port has its own save system.
- First run: `memset` stored to address 0 during video init. With four 256 KB thread stacks the heap (about 3 MB
  between `_end` and the stack) no longer had room for the per-screen `memalign` buffers next to gsKit's queues.
  Fix: the four 160 KB pixel buffers are static (.bss).

State: four instances reach the file select, no TLB misses or fatal errors in 60 s. At real-time speed PCSX2
shows about 12-14 fps: four software renderers cost about 4.2 M EE cycles each, against 4.9 M per frame for
everything. Players 3-4 have no controller yet (multitap support is still to come).

## Step 28: the link between instances, scripted input, and a linked replay on the PS2 (2026-11-24)

Goal: run a recorded replay in PCSX2. Both recordings are linked two-GBA runs, so the instances needed a link first.
(`tools/fs_walk.inputs` turned out to walk into A Link to the Past: mGBA shows its intro from frame 1,500. Its main
loop busy-waits on a RAM flag its VBlank interrupt sets, which the port doesn't run outside VBlankIntrWait.)

- **Link, at the transfer level (`src/ps2/link.c`).** The game's link layer is in `src/rom2.c`: `sub_0800C41C`
  init, `sub_0800C658` queues a 20-byte payload, `sub_0800C75C` (VBlank, parent only) starts a packet,
  `sub_0800C54C`/`sub_0800C6A8` take received ones. It also has the serial/Timer3 handler `sub_0800C7E8` (copied to
  EWRAM). A packet is 13 16-bit transfers: the parent's 0xFEFE, then 12 halfwords from every player.
  `ps2_link_exchange` runs after every instance's frame. While the parent's SIOCNT busy bit is set, it gathers each
  instance's SIOMLT_SEND, writes SIOMULTI0-3 into every instance, and runs a C port of the handler on each
  instance's memory (`ps2_inst_ptr`: the mapped memory for the running instance, else its saved copy). SIOCNT
  reads (`io.c`) report the cable's status: SD high, SI low only on instance 0 (parent), ID = instance.
  No serial timing or interrupts. Packets land between frames.
- **The EWRAM helper.** `sub_0800C6A8` calls an ARM routine the game copies to 0x02030950 (from 0x08000318) through
  a cast function pointer. On the PS2 that jumped into GBA bytes and executed them as MIPS, and the EE died with
  interrupts off. `ps2_link_take` is that routine in C, under `PLATFORM_PS2`.
- **AgbMain returns** to switch games (crt0 then runs init again): `instance_main` loops.
- **Scripted input (`src/ps2/input.c`)**: `host:replay_p<n>.inputs`, the mGBA runner's format, replaces pad n;
  keys for frame k+1 are set after frame k, as in the runner.
- **FS_ONLY on the PS2** (`Makefile.ps2`, default on): picking a file starts Four Swords, as `recordings/fs_only.gba`
  does, so `tests/intro_linked.inputs` applies. `INSTANCES=n` sets the player count.
- **The lobby.** `sub_080368D8` resets the link whenever a player who was ever received is missing from this frame's
  packets. Every frame must carry everyone, which the between-frames exchange does. Both instances reached
  "Linking with other systems…" with the right badges, then the lobby step-5 hold (`gUnknown_03000FC0` = 02 05).
  The PS2 gets there about 200 frames later than mGBA, so the recorded presses run out first. With A/Start presses
  added after frame 1,400 (`build/ps2/replay_p*.inputs`, not the test file), the instances go on to Choose a Stage
  and into a stage together.
- **Code kept as bytes in the asm.** Five fixes on the way into the stage:
  - `sub_08008CB4.inc` held three Thumb handlers and their jump table (0x08008D00) as `.byte`s, so the translator
    never generated them. They're now written as instructions with labels (`sub_08008D0C/D24/D50`,
    `gUnknown_08008D00`, `gUnknown_08008CC0`). The literal pool in `sub_08008E5C.inc` names them, and
    `sub_08008D8C`, symbolically. Same bytes: `make compare` OK.
  - General fix: such raw ROM addresses can't be relocated by the PS2 link. `tools/ps2/gba_copies.py` lists every
    global-state copy's GBA address (from the matching ELF). `gstate_run` and `find_entry` map a ROM address with
    no entry to the same offset in the copy's PS2 bytes (`ps2_gba_copy`).
  - `gstate2c.py`: a function whose offset 0 doesn't decode (hand-written rom1 routines that start with their
    tables, e.g. `sub_0800505C`) is no longer dropped when other entries decode. 24 native-only functions down
    to 18.
  - Division by zero: GCC guards divisions with `teq`, the GBA's libgcc returns 0 (`Ldiv0`), and the game relies
    on it (`sub_08012B64`, a random pick among none). The trap handler (`crash.c`) now sets HI = LO = 0 and
    continues. `crash.c` reports over SIO (it used `printf`, which never showed).
- **Debugging aids:** the watchdog's stuck report lists the EE threads' states (that's how the "everything asleep"
  cases were told apart); `ps2_icall` stops on targets below 0x00100000 instead of jumping into the kernel.

State: two instances go from empty saves through the link lobby into the same Four Swords stage in PCSX2 (15,000+
frames, no crash or TLB miss). Not yet: frame-exact comparison with mGBA (the PS2 runs a different number of frames
through loading), the original replay scripts unmodified, A Link to the Past.

## Step 29: video modes and the two-player layout (2026-11-24)

The user's spec: one player 240p by default, with 480i, 480p and 720p options; 240x160 centred 1:1 in 320x240p,
2x (480x320) in 480p, 3x (720x480) inside the 854x480 anamorphic frame in 480p 16:9. Two players: 4:3 480p, P1 on
the top half and P2 on the bottom half, each centred.

- `src/ps2/video.c` has a mode table (GS mode, interlace, buffer size, the width the screen spans in square pixels,
  one-player scale). The GS setup follows `../psx-to-ps2-HAL/src/ps2/display_ps2.c`: gsKit sets the timing, then
  DISPLAY1/2 get MAGH = DW / buffer width - 1, centred. 720p is a 640x720 buffer doubled horizontally, 16-bit so two
  buffers fit in GS memory. 16:9 is a 640-wide buffer: square-pixel widths are scaled by 640/854.
- Layout (`place`): one player at the mode's scale (720p: 4x, 960x640; 480i: 2x, both my choice, the spec didn't
  say); two players at 1:1 (240x160), stacked with no gap, the 240x320 pair centred in the frame (the user's choice after trying 1.5x and 1:1 centred per half); three or four in a 2x2 grid.
  Non-integer sizes (1.5x, the 16:9 squeeze) use bilinear filtering, whole multiples stay nearest.
- Not in a menu yet: `ps2_video_mode` comes from `make -f Makefile.ps2 VIDEO_MODE=0..4` (240p, 480i, 480p, 480p 16:9,
  720p); without it, 240p for one player and 480p for more.

Checked in PCSX2 (software renderer): two players in 480p reach the stage one above the other; one player in 240p,
480p 16:9 and 720p shows the centred title screen. No TLB misses. One player alone stops at "Linking with other
systems" since Four Swords needs a link partner; single player is a later feature. 480i and plain 480p one-player
weren't run (same code paths as 480p).

Aspect check against mGBA (user asked): PCSX2 screenshots looked too wide because the user's `PCSX2.ini` has
`AspectRatio = 16:9`, which stretches the 4:3 output by 4/3 (a screen measured 316x158, ratio 2.0, against mGBA's
240x160, 1.5). The port's output was right. Screenshot runs now pass `--set "AspectRatio=4:3"` to `pcsx2_run.py` (16:9
for the 16:9 mode); with it the screens measure 306x204, 1.5. The earlier 240p/16:9 shots above were taken stretched.

## Step 30: wide view, step 1: the renderer draws more than 240x160 (2026-11-24)

Goal (user): try one player at 320x240 and two players at 640x240 each by drawing more of the game world, not
stretching. Step 1 only changes the renderer, to see what the unchanged game puts in the extra area.

- `make -f Makefile.ps2 WIDE_VIEW=1` (off by default): one player 320x240 (1:1 in 240p, 2x in 480p), two players
  640x240 each, filling the 480p frame one above the other. Three or four keep 240x160.
- mGBA renderer (`src/ps2/mgba`): `GBA_VIDEO_HORIZONTAL/VERTICAL_PIXELS` are now the variables `ps2_view_w/h`; line
  buffers, the scanline cache and its dirty bits are sized for 640x240. Bitmap modes keep the GBA's 240x160 layout.
  Sprites: x is negative only when the sprite wraps past 511 (mGBA sign-extended x 256-511, so a 320-wide view lost
  them), and below a taller view means y up to 255. Window registers are 16-bit internally; a window edge at 240/160
  (the GBA screen's edge) becomes the view's edge.
- Memory: the four 640x240 pixel buffers didn't fit the ~2 MB EE heap (gsKit's allocation came back NULL, stores near
  0x30000000). One 1.2 MB pool now holds two wide or four normal screens, and gsKit's draw queues are 64 KB/16 KB
  instead of its 1.25 MB default (a clear and a sprite per screen each frame).
- Check: at each dump frame the wide build also draws the GBA's own 240x160 from the same state
  (`frame_p<n>_<frame>_gba.ppm`). Its pixels equal the wide frame's top-left 240x160 in all 10 dumps (title, Choose a
  Stage, the stage while walking).
- Build bug found on the way: mGBA objects didn't depend on mGBA's headers, so after the struct change
  `software-mode0.o` (text backgrounds) kept the old layout and the stage drew with no backgrounds. `Makefile.ps2` now
  rebuilds them (and `video.o`) when a header changes.

What the extra area shows (PCSX2, two players with P1 walking, and one player at the lobby):
- Backgrounds repeat every 256 pixels across: the maps are 256 wide (32 tiles), so the room, and the HUD layer with its
  hearts and rupee counter, appear two and a half times on a 640-wide screen.
- Below line 160: HUD-layer rows the game never fills (old tiles), black and stray tiles in the stage, tile data as
  garbage on the title.
- Sprites the GBA keeps out of sight become visible: the switches' sprites again below the screen, the "YOU / P1"
  marker parked at x 250 in the lobby.
- No other players or enemies appear in the extra area: the repeated room is the map wrapping, not more of the room.
- Cost: wide two-player drawing is ~19M EE cycles a frame (4 frames of time), against ~6M for 240x160; about 12 fps.

Not done: game side (map streaming, camera, culling, HUD), and a faster renderer. Found on the way, not from this
change: with the A-only lobby replay, the EE executes a word that looks like a PS2 code address around frame 1770
("Unknown R5900 SPECIAL", then a TLB miss at 0x24a00), in the normal build too. To investigate.

## Step 31: survey of the video features the game uses (2026-11-24)

For the GS renderer plan: which GBA video features need GS support. `mgba_run --survey FILE` wraps mGBA's renderer
so every video register write is seen with its scanline (any write during lines 0-159 is a mid-frame change,
whatever caused it), and logs per frame: display mode, BG types, windows, blend settings, sprite attributes
(visible sprites only), HBlank DMAs and HBlank/VCount interrupts. Runs: `tests/intro_linked.inputs` (boot, file
select, name entry, game choice, to Choose a Stage; 1,700 frames) and session 1 (44,522 frames, one stage).

Found:
- **Mode 0 only**: four 16-colour text BGs. No rotating/scaling BGs, no bitmap modes, no 256-colour tiles. BG mosaic
  bits are set on some screens, but the MOSAIC register stays 0 (no visible effect).
- **Sprites**: rotating/scaling sprites in the stage (from frame 4388; double-size ones around frames 28,867-32,705).
  No semi-transparent sprites, no sprite window, no sprite mosaic, no 256-colour sprites. 2D tile mapping on Choose a
  Stage.
- **Blending**, rare and on menus, apart from fades:
  - full-screen fades: brighten or darken with every layer a first target (stage start and end);
  - alpha eva 12 + evb 8 (sum 20, not 16), BG2 over BG3, file select and name entry (frames 337-837);
  - alpha eva 4 + evb 12, BG1 over everything, the A Link to the Past / Four Swords choice fading in (847-940);
  - brighten on BG2 only, the A Link to the Past title fading (1546-1585).
- **Per-scanline effects**, two:
  - HBlank DMA to WIN0H (the window's left/right edges per line) with a darken fade outside the window: the diagonal
    wipe from Choose a Stage into the stage, and out of it (1701-1752, 44297-44415);
  - HBlank DMA to BG3HOFS (BG3's horizontal scroll per line) during the game-choice transition (846-938).
  A VCount interrupt at line 0 is on all the time, but writes no video registers mid-frame (DISPCNT on 4-6 frames
  only, at transitions).
- **Windows**: window 0 only: the wipe above, and on the file select/name entry (425-740). No window 1.

Limits: one stage and the menus. Other stages, bosses, the pause and results screens and game over aren't covered;
more recordings would need the same check.

## Step 32: per-line effects (HBlank DMA) and the VCount interrupt (2026-11-24)

The survey (step 31) found two per-line effects driven by HBlank DMA. The port drew neither.

- **Why no HBlank DMA ever started:** the game starts it from its VCount interrupt, not VBlank. The VCount handler
  alternates: at line 0 `process_dma_request` (src/main.c) starts DMA0 from a queued request and moves the match line
  to 32; at line 32 `sub_0800B7FC` runs the m4a sound mixer and moves it back to 0. The port only raised VBlank.
  `ps2_vblank_wait` (src/ps2/frame.c) now raises the VCount interrupts too, after VBlank and before the frame is
  drawn, each line once a frame in line order. Three wrong turns:
  - clearing DISPSTAT's VBlank flag for the VCount call hung the file select (`sub_0801484C` polls that flag): the
    port keeps it set between frames, as before;
  - the port calls the game's handler table entries directly (VBlank is `INTR_TABLE + 4`), not its dispatcher, so the
    first try ran the VBlank handler twice; VCount is `INTR_TABLE + 8`;
  - the line-32 handler reaches the sound mixer (`sub_081339D4`, native ARM, not translated). Shortcut until sound is
    ported: frame.c does only its hand-back (DISPSTAT line 0, table entry back to `process_dma_request`). The table
    holds the PS2 addresses of those C functions, not GBA addresses.
- **Drawing:** `video.c` applies each active HBlank DMA's table while drawing: line y gets entry y - 1 (written
  through the renderer's register write), and after line 159 entry 159 goes into the I/O register, where the GBA's
  last transfer leaves it.
- **Check against mGBA** (`recordings/fs_only.gba`, `tests/intro_linked.inputs`; the PS2 build is FS_ONLY, the full
  ROM goes elsewhere): the HBlank DMA here is the window wipe that opens Choose a Stage (mGBA frames 1305-1409).
  PS2 frames 1476-1496 are pixel-identical to mGBA frames 1306-1326, both players. From 1500, 19 pixels differ on line
  0 (cause not found; the last-entry change didn't affect it). From 1508, 1,300-2,200 pixels along the wipe's edges, and no
  mGBA frame matches exactly; the frame offset also changes by one (170 to 169) there, so probably a lag frame on
  the GBA (interrupt-driven wipe vs main-loop clouds), which the port doesn't reproduce. Not proven.
- No TLB misses in the run. The stage-entry wipe (HBlank DMA to WIN0H in session 1) and the BG3 wave (game choice,
  not reached in FS_ONLY) use the same path.

## Step 33: GS renderer, first version: the stage matches the software renderer exactly (2026-11-24)

`make -f Makefile.ps2 GS_RENDER=1` draws the GBA screens with the Graphics Synthesizer (`src/ps2/gsrender.c`), covering
what the survey (step 31) found in the stage: mode 0 16-colour BGs, sprites (1D/2D mapping, flips, rotating/scaling
ones as textured triangles), window 0 with per-line edges, and brighten/darken fades.

- Each frame per instance: VRAM goes up as one 4-bit texture, 256 wide (32 tiles a row; BG tiles rows 0-511, sprite
  tiles 512-767, rearranged on the EE), and each 16-colour palette as its own 8x2 CLUT (32 of them, 256 bytes apart).
  Layers are drawn back to front (per priority: BG3..BG0, then sprites from OAM 127 down to 0) into a 256x160 render
  target per instance, which `video.c` shows as before (no texture upload). Colour 0 is transparent through the alpha
  test. Window 0: its shape goes into the target's alpha once a frame (line runs, so per-line edges from the HBlank
  DMA cost 160 small rectangles at most); later colour writes mask alpha off, and a layer shown only inside or outside
  uses the destination alpha test. Fades: a blended rectangle (darken (0 - Cd) * evy + Cd, brighten (white - Cd) * evy
  + Cd), where the window's effect bit is on.
- Check: at the dump frames the software renderer draws the same state too, the GS target is read back
  (tp-ps2's readback, from the HAL) and compared pixel by pixel; both pictures are written (`_gs.ppm`).
- Fixed on the way:
  - a 4-bit texture's CLUT load takes 16 entries at CSA, not 256: per-palette CLUTs, loaded with CLD 4 (only when the
    palette changes);
  - mGBA expands 5-bit colour as `(c << 3) | (c >> 2)`, not a plain shift;
  - the GS samples at a pixel's top-left corner: a flipped tile's texture range must start 1/16 texel inside (u + 8)
    or its first pixel reads the next tile, and the end must stay at u (u = 0 minus 1/16 wrapped to garbage);
  - the render target shown through gsKit needs `TBW` set (normally set by an upload): rows repeated every 32;
  - per-line window edges drawn by redrawing tiles per line run overflowed the packet: the alpha mask instead;
  - the game starts DMA0 with source 0 for a frame (the BIOS, which a DMA can't read): skipped (both renderers).
- Result (2 players, intro replay): the stage frames (2000, 2400, 2800) are identical to the software renderer, 0
  pixels different on both screens; Choose a Stage 7 pixels; the lobby (3,820) and Choose a Stage's opening
  (6,000-22,000) differ by their alpha blending, not done yet. Drawing both screens: ~1.5M EE cycles a frame (the
  software renderer: ~6M); no TLB misses.

## Step 34: GS renderer: fades fixed, alpha blending (2026-11-24)

- The fade, window-mask and backdrop rectangles were sent with a PACKED GIF tag naming RGBAQ/XYZ2 but data written as
  A+D pairs (PACKED register formats differ), so they drew garbage: the brighten outside Choose a Stage's opening
  window did nothing. One A+D helper (`flat`) now draws them. Choose a Stage's opening (window wipe + brighten) became
  identical to the software renderer.
- Alpha blending (BLDCNT effect 1; the lobby, BG2 over BG3, eva 12 + evb 8): the render target's alpha carries "the
  layer here is a second target" (0x80 / 0x40, vertex alpha through MODULATE; the alpha test keeps colour 0 out at
  0x40). A first-target layer is drawn in four passes: frame buffer x evb where the flag is set, + layer x eva there
  (COLCLAMP), the layer as is where it isn't, then its own flag. Windows are scissor rectangles while blending (the
  alpha is taken); a per-line or wrapping window with blending isn't done (logged, drawn unblended) — the survey has
  none.
- Result, intro replay, 2 players, 34 frames compared per screen: 33 identical; the lobby has 3,261 pixels one level
  off (the GS adds b * evb / 16 and a * eva / 16 rounded separately, mGBA rounds the sum), none further.
- Cost: both screens drawn in ~1.5M EE cycles a frame against ~6M for the software renderer.

## Step 35: GS renderer by default; four players 1:1 in a 2x2 block (2026-11-24)

- `GS_RENDER` defaults to 1 (`Makefile.ps2`); `GS_RENDER=0` builds the software renderer, which stays the default with
  `WIDE_VIEW` (the GS renderer doesn't do the wide view yet).
- Three or four players: four 240x160 screens at 1:1, touching, the 480x320 block centred in the 640x480 frame
  (`place()` in `src/ps2/video.c`; it used to scale each screen to fill a quarter of the frame).
- Four players cost 4.6 M EE cycles a frame to draw, about 1.1 M per screen. Timing `ps2_gsr_draw` split that into
  the VRAM-to-texture swizzle in `upload()` (about 0.3 M per screen) and building the draw packet (about 0.85 M;
  sending both is small). Two changes to the packet building:
  - Tiles of colour 0 only are found during the swizzle (`sBlank`) and skipped in `draw_bg`.
  - A blended BG's tile list is built once and its packet copied for the other three passes (`draw_layer`).
    Sprites are still listed again each pass, since their list may switch PRIM.
  Four screens now cost 2.6 M a frame, two 1.2 M. Pictures are unchanged: the 2-player replay's 34 compared frames are
  all identical to the software renderer, and the 4-player run gives the same differences as before (one level of
  blend rounding in the lobby and file select).
- Four players still run at 30 fps: the game and the memory switches take 3.9 M of the 4.9 M frame, so drawing has to
  shrink further (the swizzle) and the game side too.
- The 4-player run shows the known TLB misses in `gs_sub_08003870` (Step 26: a null animation pointer in the file
  select, save-dependent); players 3 and 4 sit on the file select with no inputs. Still open.

## Step 36: shared-world plan; phase 0 step 1, timing the memory switches (2026-11-24)

- The shared-world plan (one world, a camera per player) is in `docs/Planning Doc.md` Phase 5, with phases 0-3 and
  the first estimate: 4 players from 6.5 M EE cycles a frame to ~3.2-3.8 M.
- `ps2_tlb_select` (`src/ps2/tlb.c`) now counts its cycles (`ps2_switch_cycles`); the 10-second cost line shows them
  as part of the game's share.
- Results (EE cycles per frame, 4.9 M at 60 fps):

  | run | game share | of which memory switches | game code |
  |---|---|---|---|
  | 4 players, lobby / file select | 3.92 M | 3.57 M | 0.35 M |
  | 2 players, lobby | 2.42 M | 1.78 M | 0.64 M |
  | 2 players, stage (replay ended, players idle) | 1.84 M | 1.78 M | 0.05 M |

  Each switch copies the instance's 387 KB out and the next one's in: about 0.9 M per instance per frame, ~1.15
  cycles a byte. The game code is small next to it in every scene measured.
- So the plan's estimate was wrong about where the time goes: the four simulations are cheap, copying memory is not.
  A shared world still removes the switches, but making the switches cheaper (copying less, or not at all) would also
  put 4 players at 60 fps (2.6 M rendering + ~0.35 M game) without changing the game. A busy 4-player stage still
  needs measuring; there's no 4-player replay yet.

## Step 37: phase 0 steps 2 and 3, the link packet and per-player memory (2026-11-24)

Both measured on the 2-player replay with temporary code that isn't kept: a packet log in `ps2_link_exchange`
(every transfer's words, one line per packet and player) and a dump of every instance's saved block at frames 1400,
3000 and 4000 from the main loop (`host:mem_p<i>_f<n>.bin`), diffed on the host by region and symbol
(`sym_ewram.txt`, `sym_iwram.txt`).

- Packet (7,656 logged, frames 681-4509): 12 halfwords per player. After the parent's 0xFEFE: frame counter and
  status, checksum (`sub_0800C658`), then `gUnknown_03000FD0`'s 20 bytes: a scene byte, the keys of the last 5
  frames, a frame counter, 6 zero bytes. Only inputs: the world isn't sent, each GBA computes it. A first log was off
  by one word (the 0xFEFE transfer counted as data).
- Memory (frame 3000, a stage with P1's pause menu open, each camera on its own Link): 12.9 KB of 480 KB differ, in
  31 of 120 pages. Details in the Planning Doc, Phase 5 step 3. Palettes and every sprite tile are identical, so a
  shared tile upload (Phase 2) holds; the BG maps differ (each camera's own).
- A note for cheaper switches: swapping only the differing pages isn't possible while every instance runs the
  world, because shared pages would get the world update once per instance. That only works once the world runs
  once (Phase 1).

## Step 38: phase 0 step 4, where the game uses its own player number (2026-11-24)

- The number comes from SIOCNT once: `sub_080369B4` (fs_game asm) stores the ID bits in the byte at 0x03000414,
  which the symbol file calls `gLCDRegisterBuffer` (the name is wrong; the step 3 diff showed this byte differs).
  `sub_080381A8` also keeps a pointer to the player's own record, `gUnknown_03006730 = &gUnknown_03006A30[id]`.
- `tools/mgba_run --reads ADDR` (new): every distinct Thumb load covering ADDR, with its caller, using the same
  instruction decoder as `--loads`. Session 1 replay (44,522 frames, about 2 minutes each run).
  - 0x03000414: 48 load sites in 18 functions. Kinds: "is this entity/sound mine?" (compares with an entity's
    `form`), indexes into per-player arrays (keys, the link ring buffer, player records), HUD and menus, the file
    select. List in the Planning Doc, Phase 5 step 4.
  - 0x03006730: 5 functions, mostly the file select.
- These are the branches Phase 1 makes per player. Ones the session doesn't reach, ARM code and copies of the
  number held elsewhere still need a look then.

## Step 39: where the room is kept, and how the DSi widened the view (2026-11-24)

Two questions from the shared-world and wide-view work: is the whole room in memory both players share, and how did
the DSi version change the view size.

- **The room in shared memory.** From the step 3 dumps (2 players, frame 3000, in a stage): both metatile layers
  (Step 23's buffers: map at +4, 64x64 halfwords, of 0x0201F020 top and 0x0200B320 bottom) are identical for both
  players and cover 63x63 metatiles (1008x1008 pixels), the whole stage. Drawn from the dump with the live VRAM tiles
  and palettes, the stage comes out complete. There's also a room-wide tile map, 128x128 tiles at 0x02016D90,
  complete and shared; the second layer's at 0x020231D0 overlaps other data outside the room (some of it
  per-player).
- **How the game fills the background ring.** The ROM holds the layer addresses in literal pools at 0x08008E80
  and 0x08009280: these belong to `sub_08008ED8`, Four Swords' `UpdateScrollVram` (Minish Cap's is at 0x08000108). It
  calls the IWRAM copy of `sub_08008FA4` (ARM; `src/main.c` copies it to 0x03000530) with a buffer address and
  0x02016D90. That routine copies a 32x24-tile window of the room tile map into the 32x32 ring (rows and columns
  wrap with `and #31` / `and #60`), starting one tile left and two rows above the camera.
- **The DSi version.** The ring-wrap instruction `and r3, r3, #60` occurs once in the DSi ARM9 (`reference/dsi/
  extract/arm9.bin`), at 0x0207F884, inside a copy of the same routine (0x0207F7A0). It differs from the GBA one
  in: columns wrap at 64 (`and #63`), 32 rows instead of 24, each row written as two 32-tile halves into two map
  blocks (+0x800), and the margin subtractions removed (their branches left in place, skipping nothing). The source
  is unchanged (room tile map, 256-byte stride). So the DSi uses a 64x32 map (512x256), redraws all of it, and
  centres the camera on 128/96 (Step 23).
- Plan for the PS2 wider view: Planning Doc, "Wider view". The DSi's route needs GBA background size 1 (64x32,
  also supported by the GBA) and suits up to 320x240; 640-wide views need the PS2 renderer to draw from the room data
  directly. The row/column scroll updates and the DSi's camera limits, sprite culling and HUD are still to read.

## Step 40: wide view, step 1: the GS renderer draws the room from the room data (2026-11-24)

Route (b) from Step 39: the PS2 renderer draws the backgrounds from the room data at any size, leaving the game's
background maps alone. `make -f Makefile.ps2 WIDE_VIEW=1 GS_RENDER=1` (the wide view still defaults to the software
renderer, which shows the game's maps as they are).

- Host prototype first, on the step 3 dumps (two cameras): BG2 shows the top layer (characters at 0x06000000), BG1
  the bottom one (0x06004000); screen pixel x is room pixel (camera - origin) + x, with the camera at
  `gUnknown_03000450` +0x20/+0x22 and the origin at +0x18/+0x1A, and the scroll registers equal that modulo 512.
  Room tile = metatile layer entry, its four tile entries from the layer's metatile table. All 651 visible tiles of
  both BGs match for both players.
- `gsrender.c`: the render target is view-sized (frame width `sTBW` 64-pixel units, readback likewise). Drawing
  stays in GBA screen coordinates with the 240x160 in the middle of the view (`sGx`, `sGy` added in `xyz` and the
  scissor). The backdrop, window mask clear (outside the GBA screen counts as outside window 0) and fades cover the
  whole view; BG0 (HUD) and sprites stay in the GBA screen; BG1-3 cover the view. `draw_bg` draws the tiles crossing
  the scissor band instead of a fixed 31x21. `room_check` each frame: BG1/BG2 use the room data only when their
  scroll equals the camera and the GBA screen's 31x21 tiles equal the room data; otherwise (menus, lobby, room
  changes) they're drawn from their own maps, repeating. Tiles outside the 128x128 room map show the backdrop. The
  draw packet grew from 16,000 to 28,000 quadwords.
- `video.c`: no software-renderer textures in GS memory with the GS renderer (two 640x240 ones plus the targets and
  the double-buffered 640x480 frame wouldn't fit in 4 MB). The check now draws the GBA's 240x160 with the software
  renderer and compares it with the middle of the GS frame; the `_gs` dump is the whole view.
- Result (2-player replay, 640x240 each): every check frame, 34 per screen from the lobby to the stage, is identical
  to the software renderer in the middle 240x160; no TLB misses. The stage frames show the room continuing to both
  sides, with BG3's sand pattern outside the cliffs, and the HUD in the middle strip. The normal 240x160 GS build is
  unchanged (34 of 34 identical, 1.2 M cycles).
- Cost: 3.35 M EE cycles a frame for two 640x240 views (1.2 M at 240x160); with the game's 1.84 M that's over the
  4.9 M budget, so this runs below 60 fps for now. Writing a wide check image to host: takes about 3 s.
- Still GBA-sized: sprites (only what the game puts in OAM, culled to its screen), the camera (centred for 240x160),
  the HUD and window 0.

## Step 41: vertical split, two 320x480 views (2026-11-24)

To see it (user): `make -f Makefile.ps2 INSTANCES=2 WIDE_VIEW=2 GS_RENDER=1` gives each of two players a 320x480 view,
side by side in the 640x480 frame (`place()`: two views taller than wide go side by side). GS renderer only: the
software renderer's line buffers stop at 240 lines. GS memory: two 320x480 targets plus the double-buffered frame,
about 3.8 MB of 4. Result on the 2-player replay: 34 of 34 check frames identical to the GBA in the middle 240x160, no
TLB misses; the stage shows the room's full width between the cliffs and well above and below the players. Drawing
costs 2.98 M cycles a frame for both. Same limits as Step 40 (sprites, HUD and camera still GBA-sized).

## Step 42: GS renderer draws straight into a 16-bit frame (2026-11-24)

GS memory was nearly full with the vertical split (3.75 MB of 4: a double-buffered 640x480 32-bit frame, 2.4 MB, plus
a 320x480 32-bit render target per player, 1.2 MB). Two changes, so the memory no longer depends on the number of
players or their view size (the user wants up to 9 screens on 1280x720 eventually):

- **No render targets.** `ps2_gsr_draw(fb, fbw, x, y, w, h)` draws the screen into gsKit's frame buffer being drawn
  (`ScreenBuffer[ActiveBuffer & 1]`, as `gsKit_setactive` sets it) at its rectangle from `place()`, scaled to it
  (`sKx`, `sKy` in 1/256ths, applied in `xyz` and the scissor: one player's 2x, the 16:9 squeeze). `present` now only
  flips, then clears the next buffer. The pixel check reads the screen's rectangle back from the frame (when drawn
  1:1).
- **16-bit frame** (`GS_PSM_CT16` with the GS renderer, every video mode). The GBA's colours are 15-bit, so nothing
  is lost. The 1-bit alpha holds the window mask or the blending flag (the renderer never needs both: blending with a
  window uses scissor rectangles); 0x80 writes 1, 0x40 writes 0, which is what DATE tests. The readback expands the
  16-bit pixels as mGBA does, and the check compares at 5 bits a channel: mGBA computes fades and blends in 8 bits,
  the GBA (and now the frame) in 5.
- GS memory now: frame 2 x 0.6 MB at 640x480, tiles 128 KB, CLUTs 8 KB: about 1.4 MB, the same for any number of
  players. A double-buffered 1280x720 16-bit frame (3.7 MB) would fit.
- Results: 2 players 240x160: 22 of 34 check frames identical, the other 12 (fades, frames 944-980) within one 5-bit
  level. Vertical split 320x480: 14 identical, none more than one level off. No TLB misses. One player at 2x (480p)
  draws sharp and centred; non-integer scales (16:9) are no longer smoothed (nearest sampling).
- Cost: two 240x160 screens 1.34 M cycles (1.2 M with targets). A 32-bit frame costs the same, so it's the direct
  path: most likely the frame clear now still running on the GS when the next frame's first upload goes out (that
  wait counts as drawing; the old copy sprites counted under present). A first version scaled positions with floats
  and cost another 0.05 M; integer fixed-point now.

## Step 43: shared world 5a, which memory is per player and who writes it (2026-11-24)

The user asked to go ahead with the EE-side work for many screens (shared world first). Step 5a, in mGBA:

- `mgba_run --perplayer FILE` (new): every 60 frames, every GBA's EWRAM and IWRAM against GBA 0's at the same frame;
  FILE is a byte map of everything that ever differed. `--perplayer-frames A-B` limits it to a frame range.
  Whole session 1: 15.6 KB. Much of it is from before the link: each GBA runs its own file select. Only the stage
  (frames 1800-44200, 707 comparisons), IWRAM stack (0x03007B00+) excluded: **14.9 KB**.
- Areas: 0x02000000-0x02003000, 8.5 KB (the players' own save/profile data, it seems: written by the file select and
  a few others); the sound engine (0x0202E1E4-0x02032100, `sub_08133xxx`/`sub_08134xxx`), 4.4 KB: each GBA plays its own
  sounds; 0x0202D000-0x0202E1E4, 0.7 KB (`sub_0800D6F4`, `sub_0800D788`, text and HUD code); 0x03005E60-0x03006450,
  0.65 KB (written by `sub_08000BAC`/`CFC`/`E6C`/`EFC`: likely the OAM buffers); entities 62 bytes; the rest ~0.5 KB.
- The step 3 dump's 6 KB at 0x0203C200 doesn't differ in mGBA: it was the PS2 port's own (above the GBA game's data).
- `mgba_run --writes MAP` (new): every distinct Thumb store into a byte the map marks, with its caller. 1,010 store
  sites; by function and area in `docs/shared_world/per_player_writers.txt`. The 62 entity bytes are the "view code
  inside the entity update" risk from the plan; 72 functions write there (some only in the file select).

## Step 44: shared world 5b, first pass: what kind of per-player state there is (2026-11-24)

- `mgba_run --perplayer` now also walks the 8 entity lists (heads at 0x03005960, prev/next) in both GBAs' snapshots,
  pairs entities by list position and counts differing fields per entity type/subtype (printed at the end). Session 1's
  stage, 707 comparisons: the lists never differ in length. What differs:
  - object 16, nearly every field, every comparison: `sub_08052B88`, the other players' off-screen arrows (form 0's
    `sub_08052CE4` works out directions from this player's camera; `sub_08052C0C` creates an arrow per other player);
  - players' Links (type 1) +0x50 (1,414 times) and several objects' +0x50: the sprite layer ORed with the camera
    struct's +0x12 (`e->unk50 = layer | gUnknown_03000450.unk12`, file_select.c);
  - object 65 +0x18 (3,435): `sub_0805BF9C`, a pickup: on the collecting player's GBA only, it adds to that player's
    counter (`sub_0800D67C`) and sets +0x18;
  - manager 9 +0x1F, object 46 a few fields now and then.
- Drawing: `UpdateAllEntities` (arm_ports.c) runs each entity's handler and then its draw routine `sub_080008A8`, so
  drawing for another camera can be a separate walk calling only the draw routine.
- The kinds found (view-only entities, drawing attributes in shared entities, world events with "mine?" checks,
  profile data, sound, view state) and what each becomes in a shared world: Planning Doc, Phase 5 step 5b.
- Links' +0x50 (a temporary print of the values, not kept): on every GBA the local player's Link has 0x0E in the low
  bits (0x400E / 0x000E), the other Links 0 (0x4000 / 0x0000). The camera setup (file_select.c, `gUnknown_03000450.unk12
  = 14; e->unk50 = 14` for the followed entity) puts it there: a "this is my Link" drawing attribute. The camera
  struct itself differs only in +0x00 (followed entity) and +0x20-0x27 (camera and target positions).
- The stage's frame function is `sub_08038A30` (`gUnknown_08427BCC[9]` under main state 2). Its order, and the
  calls after it in the main loop, are in the Planning Doc (5b), with a first draft of the view pass for players 1-3:
  camera (`sub_08015D9C`, whose callees `sub_08008B4A`/`sub_08008C02` are the camera struct's writers in the stage),
  a draw-only walk of the entities, the arrows, the HUD, the sprite-list finish and the flip. `sub_0800B524` (the flip)
  swaps two sprite-list buffers at 0x03005E60 and 0x03006260, which settles what that per-player area is.
- `mgba_run --bracket ADDR,...` (new, with `--writes MAP`): GBA 0, every 10th frame in `--perplayer-frames`: memory is
  copied when a listed Thumb function is entered and compared when it returns (callees included); changed bytes are
  counted as per-player (in the map) or not, and the non-per-player ones by 256-byte block. Run over the stage frame's
  calls (session 1, frames 1800-12000): the sort is in the Planning Doc (5b). Two blocks change under almost every
  function (0x02030700-0x020309FF, 0x03000B00): interrupt handlers (link, sound) running mid-function, ignored. A
  view function can also change a byte that happens to be equal on both GBAs (two cameras at the same spot), so the
  block list, not the count, decides.
- Correction: the 8.5 KB at 0x02000000-0x02003000 isn't a Four Swords profile: A Link to the Past's inventory
  (`gBow`... from 0x02002320) and `gPaletteBuf1` (0x02000030) are there, i.e. the players' own save files as loaded.
- The four unidentified calls are world or shared (tile animation `sub_08015C64`, `sub_08000434`, the spawner table
  `sub_0802B74C`, the palette effect `sub_0800C118`). `--bracket` now also sees ARM and RAM code: the entity draw
  routine (`sub_080008A8`, 0x03005AE0) changes 0.1 bytes a call and nothing per-player (it queues entities in a shared
  draw list; `sub_08000BAC` builds the sprite list from it). The resulting 5c design (overlay of per-player bytes,
  a view pass per other player, one port patch for pickups) is in the Planning Doc.

## Step 45: Link's palettes, for more than four players (2026-11-24)

The user asked whether there are unused Link colours. Found from a stage's sprite palettes (the step 3 dump) and the
ROM:
- Sprite palettes 7-10 are the four Links, loaded in one copy (`swi 0x0C` from 0x0844DD74, 128 bytes, `load_palette`
  via palette group 2). 0x0844DD74 is also the base all palette groups count from (`gUnknown_03000030`, main.c):
  groups (`gUnknown_08429750`, 18) are records {u16 byte offset, u8 first slot, u8 count | 0x80 more}.
- A search of the whole ROM for palettes on the Link template (entries 1-2 and 8-15 equal) finds only the four, and an
  identical copy at 0x0844DED4 inside a 16-palette run (group 2 loads it, then the four again over it).
- A looser search (entries 8-14) finds one near-variant at 0x0844F7D4: green with entry 2 pink and entry 7 orange.
  Group 17 loads a 12-palette run that puts it in Link 1's slot, and the group's next record loads green Link over it,
  so it's never shown. Session 1 never loads it at all.
- So no fifth colour exists; the Planning Doc's "more than 4 players" section has what new ones would need.

## Step 46: shared world 5c, first version (2026-11-24)

`make -f Makefile.ps2 SHARED_WORLD=1` (off by default; `SHARED_CHECK=1` adds a check). `src/ps2/shared.c`:

- **Overlay.** `tools/ps2/overlay_ranges.py` turns the per-player map (`docs/shared_world/per_player_map.bin`) into
  `src/ps2/overlay_ranges.h`: 221 ranges, 49 KB. Fixed ranges are added for per-player state the map can't show
  because it stays equal between GBAs running in step (each found by `SHARED_CHECK`, below): the link state and its
  packet buffers (0x02030790-0x02030A9F), the key/packet struct (0x03000FC0-0x0300102F), the sprite-list double
  buffer's parity and pointers, HUD/text structs, the camera struct, the pause UI; and the I/O page, the IWRAM stack
  top, VRAM's per-player tiles and BG maps, OAM. The map now also has the PS2 2-player replay's stage in mGBA
  (`recordings/fs_only.gba`, `build/ps2/replay_p1/p2.inputs`), which pauses: 1,813 bytes session 1 never showed.
- **Frames.** Instances run separately until all are in the stage loop (`gMainState` 2, `gUnknown_03005050` 9); then
  instance 0's thread runs each whole frame (the world and player 0's view), and for each other player the overlay is
  swapped into the live block (`overlay_swap`: its bytes out to the holder's saved block, the player's in) and
  `view_pass` runs on the main thread: keys and link packet (`rom2_read_keys`, `sub_0800C54C`, `sub_08036864`,
  `sub_08037574`, `sub_080368A0`), the pause path or draw walk + camera + HUD + sprite list, text, `sub_0802C940`, the
  flip and `ps2_vblank_run` (frame.c's VBlank/VCount work, split out of `ps2_vblank_wait`); gCpu is saved around it.
  `ps2_inst_ptr` returns a player's saved byte for overlay offsets and the live one otherwise, so the link exchange
  works unchanged. Leaving the stage rebuilds each saved block as the live world plus its overlay.
- **SHARED_CHECK** copies EWRAM and IWRAM around each view pass and logs every changed range that isn't in the
  overlay: the view pass should change no world byte. First runs: the link state (whose corruption sent the game to
  a link-error state), sprite-buffer pointers, HUD/text structs, the camera; all added. Last run: none.
- **Bugs on the way.**
  - The range generator merged the IWRAM stack top (0x47B00-0x47FFF) with the I/O page (0x48000) because the offsets
    touch: the copy ran past IWRAM's end instead of swapping I/O, so player 0 showed player 1's scroll registers. It
    now never merges across a region boundary (and asserts it).
  - `sub_080008A8` (thought to be the draw step in Step 44) builds the collision lists. The draw step is
    `sub_08003688`: a visible, on-screen entity goes into one of four draw lists (pointers at 0x08003508), which
    `sub_08000BAC` turns into sprites. Without a draw walk player 1 had no sprites.
  - Debug dumps with one large `fwrite` from a TLB-mapped address (0x02000000) wrote zeros: host file I/O hands the
    pointer to the IOP, which can't follow the mapping. Staged through kseg0 (unused RAM at 0x01F00000) they're right;
    the comparisons made before that were invalid and were redone.
- **Results** (2-player replay, against the separate-instance build): copy 0's memory (all regions; only DMA3's
  count register byte differs) and player 0's screen identical at every check frame (34). Player 1's screen identical
  until the pause; in the paused frames the bar and some sprites differ. Its memory differs in: the pause flag
  (`gUnknown_03000E20` +0x11), the pause UI (0x0201EF18), text (0x0202A5E0, 0x0202D550...) and its glyph tiles (VRAM
  0x06005400+), the camera's fields past +0x27, a few entity bytes, and the sprite list: 5 extra shadow-like sprites
  (tile 768/769), because the draw walk calls `sub_08003688` for entities the real frame doesn't. The pause is decided
  per GBA inside the stage frame (menu for the player who paused, the "Pn PAUSE!" bar for the others), which only
  player 0 runs now.
- **Cost:** the game's share for two players 0.51 M cycles a frame (1.84 M separate), no memory switches; drawing
  1.3 M.

## Step 47: shared world 5c, the pause and the sprites (2026-11-24)

- **Two hand-added overlay ranges were too wide.** "Sprite-list buffer pointer" 0x03000E30-0x03000E3F also covered
  `gUnknown_03000E20.unk11` (paused) and `.unk12` (stage cleared), and 0x03005E00-0x03005E0F was merged up to
  0x03005E26, over `gUnknown_03005E10`, the players' newly pressed keys (`sub_08037750`, read by the pause check
  `sub_0803781C(8)`). All three are world state the view pass reads but doesn't compute, so player 1 saw a stale
  pause flag and stale keys. The ranges are now 0x03000E34 and 0x03005E04 (the symbols there), and
  `overlay_ranges.py` has a WORLD list cut out after merging (0x03005E10-0x03005E17: the map marks them because the
  GBAs ran a frame apart).
- **That exposed a crash** (wild jump into the ELF's data, around frame 1370): bisected to the narrower overlay, then
  found with memory dumps of both builds around it. The unpause clears the world's pause flag in instance 0's frame,
  before player 1's own last pause step (`sub_0802D988`'s state 3 back to 0) has run, so player 1's pause UI state
  stayed at 3 and the next pause ran past its table. The view pass now takes the pause path while the player's pause
  UI state (0x0201EF18) is non-zero too.
- **Draw replay instead of the draw walk.** `GSTATE_TRACE` (include/gstate.h) calls `ps2_gstate_seen(r0)` when the
  entry address equals `ps2_gstate_watch` (one compare per gstate function entry; 0 unless the shared world sets
  it). The shared world watches `sub_08003688` and records the entity of every call in instance 0's frame; the view
  pass replays exactly those, in order (the arrows run their whole update). The 5 extra shadow sprites are gone.
- **VRAM 0x06004000-0x06005FFF was too wide as well.** It held animated BG tiles (the wall gems) and the text glyphs,
  which are world: player 1's gems were a frame of animation behind. Dumping both players of the separate build
  (frames 1330-1375) showed only 0x06004C00 and 0x06005000 (64 bytes each) differ between players; with the
  planning doc's 0x06004000 from session 1 those three tiles are the overlay now (shortcut: two scenes seen).
- **Result** (2-player replay): both players' screens identical to the separate build at all 34 check frames, no TLB
  misses, `SHARED_CHECK` silent. Overlay 224 ranges, 41 KB. Game share 0.39 M cycles a frame (1.84 M separate, 0.51 M
  in Step 46); drawing 1.34 M. Player 1's memory still differs in ~45 bytes that don't reach the screen.

## Step 48: shared world with four players (2026-11-24)

- **Inputs, for now:** players 3 and 4 had no script and sat on file select, so the link never finished. Copies of
  `build/ps2/replay_p2.inputs` as `replay_p3.inputs`/`replay_p4.inputs` (build files, not committed) take all four
  into the stage. Real 4-player inputs are left for later.
- **First run:** four screens in the stage, each with its own camera and YOU marker, but players 3-4 had no hearts and
  their equipped-item icon (the shield, which every player starts with here) in the wrong colour. Tried and ruled out: the
  whole VRAM 0x06004000-0x06005FFF per player again; sharing only 60 frames after all four reach the stage; the whole text/HUD area 0x0202D000-0x0202E1E3 per player.
- **Cause:** dumps of both builds at frame 2800 showed players 3-4's `gUnknown_03006730` (pointer to the player's own
  record in `gUnknown_03006A30`, 0x90 bytes each) as 0x03006A50/0x03006AE0 instead of 0x03006B50/0x03006BE0. The map
  comes from two GBAs, whose pointers (0x03006A30, 0x03006AC0) differ in the low byte only, so only that byte was in
  the overlay; the second byte came from player 0. `overlay_ranges.py` now widens every map run to whole aligned
  words (183 ranges, 42 KB).
- **Result:** all four HUDs right; render 2.67 M + game 0.58 M cycles a frame of 4.9 M (60 fps); no TLB misses. The
  2-player replay is still identical to the separate build at all 34 check frames. The 4-player run isn't compared
  pixel for pixel: with the copied scripts the separate build reaches the stage at a different frame.

## Step 49: a 3x3 layout for up to 8 screens at 720p (2026-11-24)

- `make -f Makefile.ps2 SCREENS=8 WIDE_VIEW=1 GS_RENDER=1 SHARED_WORLD=1` (GS renderer only). 720p gets its full
  1280-wide frame under `SCREENS` (the existing 720p mode is a 640-wide buffer doubled; two 1280x720 16-bit buffers
  take 3.7 MB of the GS's 4 MB, and the GS renderer allocates only its 136 KB of tiles and CLUTs). `place()` puts
  screen i in a 426x240 cell of a 3x3 grid (1280/3 rounded down to even; 720/3), skipping the centre, which stays black;
  the view is the cell's shape at 1.5x, 284x160 GBA pixels with `WIDE_VIEW`, or 240x160 centred in the cell without.
- Shortcut until the game has more than four players: screens past the instances repeat them (`ps2_video_render`
  draws player i again at screens i+4...), so the drawing cost is that of eight views.
- Checked with a one-off readback of the whole frame at frame 2800 (the PCSX2 window shrinks the 1280x720 output):
  eight views in place, the centre black. Each view's HUD sits at the GBA screen's position (the wide view's HUD step
  isn't done). Cost: render 6.77 M + game 0.58 M cycles a frame of 4.9 M, so 30 fps.

## Step 50: the 3x3 layout at 1:1 (2026-11-24)

- Step 49's views were 284x160 GBA pixels scaled 1.5x into the cells (uneven pixels, little more world). With
  `SCREENS` and `WIDE_VIEW` each view is now the whole 426x240 cell at 1:1: about 2.7 times the GBA's area, every
  pixel drawn once. Only the backgrounds fill the extra area for now (the wide view's sprite, camera, HUD and window
  steps are still to do).
- **Overflow found on the way:** at 1:1 the GS renderer's pixel check runs, and each screen's software-renderer
  buffer was a slice of a fixed pool (two 640x240 views); at a 448-pixel stride the third and fourth slices ran past
  it, and the renderers' setup cleared gsKit's state (the log showed a 155963028x-1974037311 frame and the GS
  allocations at 0, then TLB misses in `gsKit_set_test`). Under the GS renderer the software renderer only draws the
  check's picture, which is used at once, so every screen now shares the first slice.
- **Result:** the GS drawing's centre 240x160 matches the software renderer pixel for pixel in every check (frames
  1300, 1600, 2000, all four players); a frame readback at 1700 shows the eight 426x240 views with the room in the
  middle and sand around it. Drawing costs 11.4 M cycles a frame (8 views; 6.77 M at 284x160): about 20 fps.

## Step 51: survey of the 4-player limits (2026-11-24)

Greps over the headers, the decompiled C and the asm, and the link map (details in the planning doc's "more than 4
players" section). Every per-player array is exactly four long and packed against the next global, so none can grow
in place; the code that walks them is 20 loops and a handful of unrolled four-way checks. Correction: about 186
functions that use these arrays are still asm only (run as gstate translations reading addresses from the ROM's
literal pools), so moving an array by linker symbol doesn't reach them; the first count took every file in
`asm/non_matching` for a C draft, but many are plain includes. A
place for bigger arrays: the EWRAM mirror (0x02040000), mapped today to the same memory as 0x02000000, can be given
256 KB of its own. Not done yet: checking each `& 3` on a player number, and data tables of four in the ROM (spawn
points, HUD slots) beyond the Link palettes (Step 45).

## Step 52: room for 8 players (2026-11-24)

- **Where:** a new TLB entry was the plan, but the kernel leaves exactly 9 entries free and the port uses all 9
  ("tlb: no free TLB entry for 02080000"). The I/O entry maps 8 KB at 0x04000000 and the GBA's registers are only the
  first 1 KB (`IO_()` in include/auto.h sends only 0x04000000-0x040003FF to io.c), so its second page, 0x04001000, is
  plain memory inside every player's block (offset 0x49000). tlb.c's region table gets an entry there that is copied
  per switch but not mapped (`NOMAP`). Saved blocks are 512 KB apart now (eight fit below 0x01D00000; `SHARED_CHECK`
  uses block 8).
- **What moves** (PS2 build only, `tools/ps2/moved.py`): `gUnknown_03006A30` (player records), `gUnknown_0200B1D0`
  (link key ring), `gUnknown_03000940`/`gUnknown_03005E10` (keys held/pressed) and `gUnknown_03000FC0` (keys and link
  packets), each with room for 8. `gba_syms.py` moves every symbol inside these ranges; the translated asm follows on
  its own (its literal pools are relocations against the symbols, `.4byte gUnknown_03006A30`).
- **The catch:** the first run showed both players' Links in other poses than the separate build: the ROM image the
  game reads at 0x08xxxxxx is the original bytes, and its data tables (the record pointers at 0x08000FF4...) still
  pointed at the old places. `fix_elf.py` now changes every aligned ROM word that points into a moved range (798;
  shortcut: a plain number in those ranges would be changed too, none known). `overlay_ranges.py` translates the
  per-player map and its fixed ranges to the new places.
- **Result:** 2-player shared replay identical to the separate build at all 34 check frames; 4-player shared run
  identical to Step 48's at all 88 saved frames; no TLB misses, same cost. The game still loops over four players.

## Step 53: one world, first version (2026-11-24)

- `make -f Makefile.ps2 INSTANCES=2 SHARED_WORLD=1 ONE_WORLD=1`: only instance 0 runs the game (one thread; main.c
  `GAMES`). Only keys cross the link (Step 37), so on the cable the other players send exactly player 1's words
  (`ps2_link_exchange`: valid packets, player 1's keys; the lobby sees everyone press what player 1 presses). When
  instance 0 is in the stage loop the shared world starts as before, and each other player's overlay is filled from
  player 1's, with its player number (0x03000414) and record pointer (`gUnknown_03006730`) set. From then on the view
  passes read each player's pad and send its packets, as in Step 46.
- **Result:** file select (player 1), the lobby and the stage reached with 2 players at 60 fps, game share 0.30 M
  cycles a frame, no TLB misses; the other players' screens are black until the stage. Wrong: player 2's view shows
  player 1's YOU marker and follows Link 1. About 40 places decide something per GBA from the player number at stage
  start or during play: the local Link's marker flag (`sub_08042DB0`, `sub_0804B788`, `sub_08051F94`), the camera
  target (`gUnknown_03000450.unk0`, fs_game.c 4547), the other players' arrow objects (`sub_08052C0C`), pickups
  credited on the collector's GBA (`sub_0805BF9C`, `sub_08055A08`). In the two-instance shared world each GBA did
  its own before the stage; with one game only player 1's exist.

## Step 54: one world, each player's own view (2026-11-24)

What a GBA sets up for itself, now done per player when the copies are made (`ps2_shared_try_enter`) or per view:
- **The view pass never ran** for player 2: `sub_08037554` (`gUnknown_03000FC0.unk8 == 2`) stayed false. Traced with
  temporary logs: the copy of player 1's link state made it a parent (`gUnknown_02030790.unk0` 8; a child has 0, and
  only the parent starts packets at VBlank), and its own row of the key ring held player 1's "not yet received" marks
  (0xC000), which only packets from others fill, so the session's sync step (`sub_08037300`) waited forever. Both
  set right at the copy; the whole 4-row key ring is now per player (the map, from two GBAs, had rows 0-1).
- **Camera:** each player's camera struct gets its own Link as the followed entity (`gUnknown_03000450.unk0`).
- **BG streaming** (`sub_08008ED8`) added to the view pass after the camera: with its own camera, player 2's BG maps
  (copied from player 1's) showed garbage.
- **YOU marker:** object 46 form 0 (`sub_0805792C`), created by the local GBA alone over its own Link in that Link's
  palette. Each view draws it over its own Link (position with the same bob offset, palette form + 7), restored after
  the sprite list is built (`sub_08000BAC` reads the entity's position, not the draw step). A first guess (manager 9's
  drawing bit) was wrong: a log of the replayed entities showed no manager drawn.
- **Testing:** the replay scripts press A and Start every 30 frames through the stage, so the game is paused most of
  the time and the views drew nothing. For these runs the scripts keep their menu inputs to frame 1225 and then walk
  the two Links apart (scratch copies in `build/ps2`, not committed).
- **Result:** both views follow their own Link, with their own YOU marker, BG and sprites; no TLB misses. Left:
  player 2 has no off-screen arrow for player 1 (the arrows are created per GBA for "the others"), pickups.

## Step 55: one world, the off-screen arrows; four players (2026-11-24)

- Object 16: the manager (form 0, `sub_08052CE4`) works out each other player's direction from the viewer's camera
  into its bytes 0x68 + player; each arrow (form 1, `sub_08053124`) reads its target's byte, and its update hands it
  to `gUnknown_03006C80.unk70`, from which the stage frame's `sub_08052A88` draws it. A GBA creates arrows only for
  the others (`sub_08052C0C`), so in one world there was none for player 1.
- `ps2_shared_try_enter` creates the missing arrow (`CreateObject(16, 1, 0)`, manager and Link 1 as on another GBA,
  `unk70` slot after the others). Per view: the viewer's own byte is set to "none" (0xFF; the manager skips it) and
  the manager runs first (the new arrow can sit before it in the lists, and then read last view's direction); after
  the views player 1's byte is reset. `sub_08052A88` added to the view pass, its rotation counter (`unk6C`, the
  world's) kept. Three runs with temporary logs found these: the arrow existed with a direction but never had its
  draw bit (only `sub_08052A88` sets it), and the manager's order.
- **Four players** (scratch scripts for players 3-4: menu inputs, then walking): every view has its own Link, YOU
  marker in its colour, BG and arrows; no TLB misses. To check: player 2's view at frame 2000 shows the arrows for
  players 3 and 4 at the bottom edge but none for player 1, who is also below (maybe drawn under another).

## Step 56: pickups as the collector; pressing A crashes (2026-11-24)

- Both pickups (`sub_0805BF9C`, object 65; `sub_08055A08`) start the "you got..." message (`sub_0800D67C`, which
  writes the player's own `gUnknown_02000010`) only when the collector is the local player. `AS_PLAYER(p)`
  (include/variables.h) replaces that check: on the GBA it is the same `gLCDRegisterBuffer == (p)` (the build still
  matches); on the PS2 with the world shared it swaps that player's own bytes in (`ps2_as_player`, shared.c) and
  `AS_PLAYER_END` swaps them back. A swap in the middle of a frame leaves the IWRAM stack top alone (the code doing it
  runs on it).
- Not seen working yet. Testing it needs a Link to pick something up, and a scripted A press in the stage crashes
  every build: separate instances, the two-instance shared world, and with the array move of Step 52 undone. The
  crash: Link's action table (0x08007AB8) entry 9 is a dispatcher at 0x080086DC that jumps through a 6-entry table
  at 0x080083F8 by byte 4 of the structure in r0, and lands in data. Found with the trace (`ps2_trace_on` for one
  frame; the ring of entries printed from the main loop). This is the open "bad instruction around frame 1770 in the
  A-only replay" item: the old scripts only pressed A in menus and pauses.

## Step 57: the A-press crash was a translator bug (2026-11-24)

- A temporary log on the dispatcher (the gstate entry watch, `sub_08008422__base` + 0x2BA) showed a valid index
  (r0 0x03000040, byte 4 = 0); the trace showed entry 0 (0x080086E8) running and then the jump into data. Entry 0
  calls `sub_0803D134` (fs_game, C) with a `bl` that has no relocation: the code after `sub_08008422` is kept as
  raw bytes in its asm file. `tools/gstate2c.py` took such a call as one into the same object and emitted
  `gstate_run(sub_08008422__base + 0x34D12)`: an address relative to its own copy, nothing there.
- Fix: a raw call whose target is outside the current function is resolved by name from the matching build's map
  (`zeldaalttp.map`): the target is the function's ROM address there plus the call's offset in it (the NONMATCHING
  object's layout differs, so object offsets can't be used), then emitted as a normal call (`gs_NAME` or the C
  function). Targets that aren't a function start in the map keep the old form (66 of them, printed as warnings:
  calls into the middle of functions within the same object).
- Result: a scripted A press in the stage no longer crashes (separate instances, 0 TLB misses).
- Session 1 on the PS2 (`tests/intro_linked.inputs` to frame 1600, then `recordings/session1/inputs0/1` shifted by
  1600; one world, 2 players, every 600th frame saved): 39,934 frames in 800 s, no TLB misses; both Links move, fight
  and carry items. It doesn't follow the mGBA recording: before the stage player 2 copies player 1's link words, so
  player 2's own lobby inputs are lost. From about frame 26,400 player 2's view shows only sand, without its Link,
  while player 1's arrow points to player 2: to look at.

## Step 58: replaying an mGBA recording on the PS2 (2026-11-24)

- Session 1 on the PS2 (Step 57's run) didn't follow the recording; player 2's Link ended up above the room (y -10)
  where in mGBA it was elsewhere entirely. A position log (every 60 frames) and an mGBA run with the same scripts
  (`--dump` of Link 2 at 0x030010D0) showed the runs had parted long before. Two reasons:
  - **Save files:** the PS2 loads `build/ps2/zeldaalttp*.sav`, written by earlier runs; the recording starts from
    empty saves. Moved aside for the test (then put back), the file select takes the recording's route.
  - **Frame numbers:** mGBA counts video frames, the PS2 game frames (one per `VBlankIntrWait`), so a replay drifts
    wherever the game lags (loading). `mgba_run --gameframes FILE` writes GBA 0's game frames after every video
    frame (its `swi 5` calls); `tools/ps2/to_gameframes.py` converts a replay with it (session 1: 45,190 game
    frames in 45,501 video frames).
- **Result** (separate instances, converted scripts, empty saves): identical to mGBA at frames 1800, 2400, 3000
  (file select, link, Choose a Stage); frame 1200 differs in the title's background animation, and from the stage
  (3600) the runs differ (Link 1 flashing on the PS2, a few frames off). On the GBA the VBlank interrupt keeps
  running through lag frames (animation, timers); the PS2 runs one VBlank per game frame and never lags, so a
  recording drifts once lag frames have had effects. An exact replay would need the GBA's lag modelled.
- So the recording can't check the pickups on the PS2 frame for frame; a PS2-made script (or play) is needed.

## Step 59: first play test of one world (2026-11-24)

- PCSX2 on the desktop with two pads, `INSTANCES=2 SHARED_WORLD=1 ONE_WORLD=1`, no replay scripts (a script replaces
  that player's pad).
- **Teleporting and walls:** the user's first report. The overlay held 36 ranges inside the entity slots
  (0x03001050-0x0300595F) from the two-GBA map: on linked GBAs those slots hold objects each GBA makes for itself
  (arrows, markers), so their bytes differed; in one world the same slots hold shared objects, among them the
  Links' +0x50 (collision/draw layer) and other objects' positions, and each view swapped in its own copy. The whole
  entity area is world now (`overlay_ranges.py` WORLD; 146 ranges, 42 KB). Side effect to expect: a Link may draw on
  another layer in the other player's view (the layer 14 of the followed entity is per GBA).
- **Pickups:** confirmed by the user: both Links picked up items and it worked properly (the message for the
  collector).
- **Left:** movement is still very jittery (user).

## Step 60: walking down or left teleports Links (2026-11-25)

- User, playing two pads: walking down or left makes Link flash as if hit (no health lost) and moves him north or
  east; up and right are fine; both screens agree on positions. Same in the separate-instance build (no shared
  world), so not one world.
- Reproduced with a script and a per-frame log of Link 2's y (separate instances): pressing down, y goes 788, 738,
  688... (50 pixels north a frame). Same with the array move of Step 52 off and with the translator before Step 57:
  older than both. In mGBA the user's session walks down and left normally: a PS2 port bug.
- Looked at: `sub_08001F38` (rom1, the step from the sine table `gUnknown_0813E4CC`) loads with `ldrsh` (signed,
  right). Idea being followed: down/left use the table's negative values, so something reads them unsigned or
  scales them wrongly. `tools/tr_check` can't help where the code is decompiled C (it skips those calls).
- **Found** (2026-11-25): a frame of the port's trace (`ps2_trace_on`) with Link 2's y printed at every function
  entry: y changes right after `sub_0803D350`, a decompiled C helper `s16 sub_0803D350(s16 a, s16 b)` (fixed-point
  divide) that the translated asm (`sub_0800303C`) calls. On the ARM a callee narrows its own arguments, so callers
  leave junk in the upper bits; MIPS GCC relies on the caller having sign-extended them. The asm's halfwords
  (0x0000FFF0 for -16) reached the C as 65520: only negative steps, down and left, went wrong.
- **Fix:** `tools/gstate2c.py` casts each argument of a call into C to its parameter's type when the prototype in
  include/functions.h is narrow (u8, s8, u16, s16, bool8; 86 arguments in the generated files). Left as is: indirect
  calls into C through `gstate_run` (function tables), which have no prototype to go by.
- **Result:** Link 2 walking down moves 1 pixel a frame south (788 to 827, then a wall); no TLB misses.

## Step 61: the mGBA replay through the first stage load (2026-11-25)

- **Right ROM:** the session recording replays on `recordings/fs_only.gba` (mGBA on `baserom.gba` takes the game
  select to A Link to the Past). `mgba_run --dump N-M:ADDR:LEN` dumps every frame of a range; the PS2 side logged
  0x03001050-0x0300114F every 30 game frames (temporary code, removed), compared by the nearest mGBA frame.
- **Lag frames (user's question: rendering/processing or link waits?):** sampling GBA 0's pc on each lag frame,
  the two big bursts (80 and 78 frames) are room loads: LZ77 decompression (`sub_0801484C`) and the tile-object
  scan of the whole room (`sub_08015AC4`, `sub_0800932C`); the small menu bursts are text drawing (`sub_0800F0A0`)
  and BIOS interrupt code. The user's idea (pause the PS2 through them) is what the converted inputs do already; the
  GBA's VBlank handler still runs on lag frames, so `to_gameframes.py ... LAG` writes `build/ps2/replay.lag` and
  `frame.c` runs the VBlank handler that many extra times at the end of that game frame (`input.c` loads it). It made
  no difference: the replay stays exact through the 80-frame burst at game frame 3,303 either way.
- **The real break, the first stage load:** the PS2 matched mGBA through Choose a Stage (one frame ahead, see
  below), then hung on a black screen with 50 TLB misses: `sub_0803857C` stored through s0 = 0xC64 where it held
  0x03000000, `gs_sub_0800935C` got an entity of 0xC26, `AgbMain` loaded 0x6D52. Tried first, wrong:
  - lag VBlanks (above); removing the narrow-argument casts of step 60 (no misses, but the down/left bug back and an
    earlier split, so the run never got there);
  - a stack overflow into the trace ring: the gstate stack (from 0x02040000 down) had 3.5 KB above the 12 KB ring at
    0x0203C200. The ring moved to PS2 memory (`ps2_ring`, frame.c; the stack now has 16 KB) and every gstate entry
    checks a floor (0x0203C100, fatal below). The deepest sp in the replay was 0x0203FF74, 140 bytes: not it.
    Kept anyway (the game's own data ends at 0x0203BF02, mGBA).
  - A wrapper around `sub_0803857C`'s calls hid the bug (LTO no longer inlined them): a hint it was in a call.
- **Cause:** `ldscript.txt` made `sub_08009380` (a second entry point, tile at position/layer) the alias
  `sub_0800935C + 0x24`. On the PS2, `sub_0800935C` is a compiled MIPS function, so C calls to `sub_08009380`
  (file_select.c, the room's tile objects) jumped 0x24 bytes into its MIPS code. Found by making the bad entry fatal:
  the ring (lr = the C-entry marker) showed a C call right after `sub_0800932C` calls.
  **Fix:** a real `.global sub_08009380` label in `asm/non_matching/rom1/sub_0800935C.inc` (the alias removed), so
  gstate2c gives it a C entry at offset 0x24. `make compare` OK. It was the only `+ offset` alias.
- **Result:** no TLB misses; the stage loads and the PS2 matches mGBA exactly (Links' entity bytes) from game frame
  6,270 to 9,720, one frame ahead throughout (from Choose a Stage on; not found yet).
- **Left:** at 9,750 Link 1's +0x4C points to another slot (0x03002050 against mGBA's 0x03001BD0), and at ~10,290 a
  `gstate_run(0)` from `sub_08009780` (FATAL: ICALL to 00000000). Before 6,270 this build's pairing also wanders
  (only an animation byte differs; earlier builds matched there).

## Step 62: the session replay in step with mGBA through game frame 18,000 (2026-11-25)

- **Saves:** replay runs write saves into `build/ps2/`, and the next run's file select then opens that file instead
  of starting a new game (the recording starts from empty slots). Several runs this session were spoiled that way;
  replay runs now start by moving any `build/ps2/*.sav` aside (scratch `cleanrun.sh`).
- **mgba_run dumps read raw** (`rawRead8`): `busRead8` goes through the emulated bus, and 400 large dumps changed the
  run itself. `--dump` takes up to 512 entries.
- **Measures:** `gRandom` (0x03000F40) per frame (a good sync check: it matched on 8,769 of the frames to the crash)
  and the whole entity area (0x03001050-0x03005960) every 60 game frames, paired with mGBA's video frame by
  `--gameframes`.
- **Fixed (each found where the PS2 first parted from mGBA):**
  - `SYMBOL+offset` literals pointing past SYMBOL (the disassembly wrote 0x08009788 as `sub_08008FA4+0x7e4`): on the
    PS2 the offset lands inside that symbol's own object (an ARM port's data, or a C entry's MIPS code for
    `sub_0800935C+0x24`). A jump table read zeros there: `ICALL to 0` from `sub_08009780` at game frame 8,771.
    22 rewritten (the function by name at offset 0 or 1, else the absolute ROM address); `tools/ps2/sym_offsets.py`
    lists any left (only crt0.s's two IWRAM-table entries, which arm_ports.c handles).
  - Flags after calls into C: raw `sub_08007A38` does `bl sub_08039A70; pop {r0}; beq`, branching on the Z the
    callee's last `and` left. C returns no flags, so the stale Z let it spawn a second entity at game frame 8,811.
    gstate2c now sets N and Z from r0 after each call into C (931 sites in rom1 alone), and `gstate_run`'s C path too.
  - `ldrsh` at an odd address: animation data at 0x0813D4A3 loops back through a halfword at 0x0813D4A7; the ARM7
    loads a sign-extended byte there (1), the PS2 a halfword (0xFF01 = -255), so the frame pointer ended 0x100 off
    (game frame 10,919). `RS16` now does what the ARM7 does; on a real PS2 the unaligned load would also have raised
    an address error. Shortcut noted: misaligned `R16`/`R32` aren't handled.
  - Debugging aid kept: `ICALL to 0` now prints the global-state registers.
- **Result:** the whole entity area matches mGBA at 200 of 201 samples (player 1) and 199 of 201 (player 2) between
  game frames 6,000 and 18,000, one video frame apart throughout; the odd samples are single frames (Link 1's slot at
  10,920, one slot at 11,040 for player 2) that match again on the next. The replay runs to frame 18,884 with no TLB
  misses. `make compare` OK.
- **Left:** the one-frame offset from Choose a Stage on; three IWRAM bytes that differ steadily (0x03000012,
  0x0300044C, 0x0300050C; the port's frame loop, not yet looked at); the session's second half (to 45,190) not checked.

## Step 63: the whole session replay in step with mGBA (2026-11-25)

- Run to game frame 57,000 with screenshots every 5,000 frames (user asked for comparisons): the PS2 and mGBA parted
  between game frames 18,600 and 18,900 and then played different games (mGBA lost the run at 20,000, "game will
  end!"). `gRandom` first differed at 18,734; the entity area at 18,740.
- **`sub_08043B94` (enemy setup) decompiled as `void`:** its asm caller `sub_08009554` reads r0 (1: no sprite slot,
  delete the enemy). The C returned whatever was in v0, so a spawner's new enemy was deleted in the frame it appeared
  and respawned every frame. Now `u32`, 0 or 1 as the original. A scan (C functions defined `void`, asm callers that
  read r0 straight after the `bl`) found no other.
- **Raw addresses of moved arrays:** enemies pick a player per frame (`sub_0800997C`: keys held at 0x03000940, and
  a table of pointers into the player records at 0x08003B54). Both were written as numbers or `.byte` runs, so the
  PS2's move of those arrays (step 52, tools/ps2/moved.py) missed them and the PS2 read stale memory: enemies chased
  differently. 10 words now name the symbols (`gUnknown_03000940`, `gUnknown_03006A30+0x28` ...). `make compare` OK.
- **Result:** the entity area matches mGBA at 90 of 91 samples per player from game frame 18,000 to 45,000 (one
  frame apart; the odd sample per player is in the last slots and matches again next sample). Screenshots show the
  same game state in every compared frame; pixel differences left are drawing (Links' shadows, sprite details, and two
  frames offset as a whole). No TLB misses to frame 57,079.

## Step 64: where the game assumes four players, from running code (2026-11-25)

- Why: Step 63's enemy targeting bug came from code the Step 51 read-through missed (`sub_0800997C`: `frame & 3`
  into a 4-entry ROM table). Two passes:
  - **ROM tables:** every aligned ROM word pointing into the per-player arrays (the moved ones and
    `gUnknown_03006C80`); runs of consecutive entries one record (0x90) apart are per-player tables. Three:
    0x08000FF4 (the four records; the disassembly labels it a function, `sub_08000FF4`), 0x08003B54 (records +
    0x28) and 0x0805D308 (the records). The rest are literal pools.
  - **Running code:** `mgba_run --writes MAP --access` with a map of the per-player bytes (1,008), whole session
    replay: 104 functions load or store them (Thumb only), 57 in C, 47 asm; 46 contain a 4-player pattern (C:
    `<= 3`, `< 4`, `& 3`, `[4]`; asm: `#3`, `#4`, `#30`, loose since `#4` is also an offset). Table:
    `docs/shared_world/per_player_users.tsv`.
- Next: go through the 46 (C first: loops to a player count; asm: confirm the pattern is a player index), the three
  tables as 8-entry copies on the PS2, and the ARM routines by reading (not in the log).

## Step 65: build checks for the PS2's moved arrays; first loops to MAX_PLAYERS (2026-11-25)

- **Checks:** `tools/ps2/raw_moved.py` fails the PS2 link when asm or data holds an address inside a moved range as a
  number (`.4byte 0x03000940`) or `.byte` run (tested: restoring one of Step 63's words makes it fail);
  `tools/ps2/sym_offsets.py` now fails too when a SYMBOL+offset past SYMBOL appears (crt0.s's two entries excepted).
  Both run in Makefile.ps2's ELF rule.
- **`MAX_PLAYERS`** (include/global.h): 4 for the GBA (the matching build is unchanged), 8 for the PS2, where the
  moved arrays have room for 8. Used in the three loops that touch only moved arrays: `sub_08037574` (other players'
  key-ring rows marked not received), `sub_08037750` (each player's held/new keys from the ring), `sub_0803883C`
  (keys cleared); `gUnknown_0200B1D0` declared `[MAX_PLAYERS][16]`.
- **Check:** the session replay still matches mGBA (entity area at 90 and 91 of 91 samples, game frames 18,000 to
  45,000); `make compare` OK.
- **Not done, needs a decision:** `gUnknown_03006C80`'s per-player fields can't grow in place, and its asm users
  reach them by base + offset (see the plan).

## Step 66: gUnknown_03006C80's per-player fields for players 5-8 (2026-11-25)

- The user chose a mirror over decompiling the struct's asm users first or widening the struct: `gUnknown_03006C80_hi`
  (include/variables.h, PS2 only) is a second `struct Struct03006C80` at 0x04001680, after the moved arrays in the
  spare page (src/ps2/tlb.c now copies 0x710 bytes of it per switch); its slots 0-3 hold players 5-8, its shared
  fields are unused. `C80_PLAYER(field, i)` picks the struct by player; for the GBA it is the original
  `gUnknown_03006C80.field[i]`.
- Converted: `sub_080383F0` (records' `unk1C` from `unk58`), `sub_08039D64` (`unkC`, `unk58`, `unk60`, `unk68`
  reset), the arrow manager (`sub_08052A88` rotation, `sub_08052B88`, `sub_08052C0C`). The rotation first used
  `% MAX_PLAYERS`, which changed the matching ROM (agbcc compiles `% 4` on the promoted int differently from `& 3`);
  `& (MAX_PLAYERS - 1)` keeps `& 3` there.
- Check: the session replay matches mGBA at 91 of 91 samples per player (game frames 18,000-45,000); `make compare`
  OK.

## Step 67: first try at players 5-8 in one world (2026-11-25)

- `INSTANCES=8 SHARED_WORLD=1 ONE_WORLD=1 SCREENS=8 GS_RENDER=1 WIDE_VIEW=1` crashed at start: the port's
  per-instance arrays were sized four (`video.c` `sView`/`MAX_INSTANCES`, `io.c`/`save.c` EEPROM). Now eight.
- Inputs for one-world tests: the converted session replay (scratch `gf_p1`/`gf_p2`, game frames). The older
  `scripts_play` copies are in video frames and leave the game at "Linking with other systems" (taken at first for a
  regression; a bisect with `MAX_PLAYERS` back at 4 ruled today's changes out).
- With 8 instances the link still reports 4 GBAs, so the game sets up a 4-player stage. Experiment (not committed):
  at stage entry the port creates Links 5-8 (`sub_08012824(n, ...)`, a tile right of player n-4's). The first
  stage frame then faults in `sub_080015A8`, `sub_0800127C` and `sub_080020C8` (pointers 0xE00000xx): Link code
  indexes the player records by the Link's player number, and the stage setup fills records only for the game's
  four players. Next: what the setup puts in a record (and per player elsewhere: sprite tiles `n << 5`, palette
  `n + 7`), done for 5-8.
- `sub_08012824` reads `unk60` through `C80_PLAYER` (player 5-8's entry instead of the next field).

## Step 68: per-player pointer tables with 8 entries; Links 5-8 in the world (2026-11-25)

- The Step 67 fault: `sub_08001D5C` gets a Link's record from a ROM table by `Entity.form`; for players 5-8 it read
  past the four entries into code (0xE00000xx). Copying records 1-4 into 5-8 changed nothing.
- `ldscript.txt` names the two per-player pointer tables `gPlayerRecordPtrs` (0x08000FF4) and `gPlayerLinkPtrs`
  (0x08003B54); `tools/ps2/gba_syms.py` reassigns the names on the PS2 to 8-entry arrays in `src/ps2/players.c`.
  The 15 ROM words that point at them now name them: `.4byte` numbers, `FrameNeedsUpdate+0x2d0`, two `.byte` runs,
  and a literal pool the disassembly had decoded as Thumb code (`sub_08003E80`, now `.4byte` words). Checked word by
  word in the PS2 ELF's copies; `raw_moved.py` also fails on the two addresses as raw words. `make compare` OK; the
  2-player session replay still matches mGBA (90 and 91 of 91 samples).
- `ps2_shared_try_enter` (ONE_WORLD, more than 4 instances) creates Links 5-8 at stage entry, a tile right of
  player n-4's, after copying player n-4's record (shortcut noted there). 8-instance run: no faults; the world runs,
  but the Links are invisible (sprite tiles `n << 5` and palettes `n + 7` belong to others) and about 100 frames in
  the flame traps fire, "You don't have enough..." and the stage ends; the 4-instance run with the same inputs goes
  on. Next: free start tiles, the Links' tiles and palette (GS CLUT), and what that message counts.

## Step 69: eight Links in a stage (2026-11-25)

- The user read "You don't have enough..." right: a Link that falls is revived for rupees, and with too few the stage
  ends. Links 5-8 started with 0 health: `sub_08012824` takes it from the player's `unk60`, and players 5-8's
  entries (the mirror struct) were empty. At stage entry the port now copies players 1-4's `gUnknown_03006C80`
  entries into the mirror (its Entity pointers `unk70` cleared).
- A third per-player table, 0x080071A8 (`gPlayerBlockPtrs`): four pointers to 0x70-byte IWRAM blocks
  (0x03000040 + 0x70 n), read by `sub_08001468`/`sub_08007364` by player number. PS2: 8 entries, players 5-8's
  blocks at 0x04001710 in the spare page (src/ps2/tlb.c copies 0x8D0 bytes of it per switch), cleared at stage
  entry. All 23 references to the three tables checked in the PS2 copies. `input.c`'s script table sized 8.
- **Result:** 8-instance one world runs a stage with eight Links and eight views, no TLB misses (frame dumps of all
  eight views at frame 3,600; writing them takes longer than the runner's 15-second stall limit, which then stops
  the run). Links 5-8 still use players 1-4's palettes and their sprite tiles clash. The 2-player session replay
  still matches mGBA (90 and 91 of 91). `make compare` OK.

## Step 70: borders between the 3x3 cells; the side-column streaks are PCSX2's software renderer (2026-11-25)

**Borders.** `ps2_video_present` (src/ps2/video.c, SCREENS builds) draws 4-pixel black lines centred on the cell edges
(x 427 and 853, y 240 and 480; 2 pixels into either cell) with gsKit sprites after the screens and before the flip,
so the black centre cell is outlined too. Checked in a PCSX2 F8 screenshot: x 425-428 black.

**The streaks.** In the software renderer's output the left column's first 256 pixels showed the right column's
x 1024-1279 (one row lower), and the right column streaked from x = 1024. A temporary readback of the whole 1280x720
frame from GS memory before the flip (ps2_gsr_read in 8-line strips, to host:) was clean in every cell, and the two
frame buffers (0x0 and 0x1E0000) don't overlap each other or the tiles at 0x3C0000. The same replay with PCSX2's
OpenGL renderer (Mesa llvmpipe in the VM, still full speed) showed a clean frame. So it's the software renderer's
display readout of a buffer wider than 1024, not the port. Test runs now use the OpenGL renderer through
tools/ps2/pcsx2_run.py, a wrapper of tp-ps2's script (CLAUDE.md).

**Checked on the side:** Open PS2 Loader's 720p/1080i (gsKit's hires mode) keep full-width buffers (FBW 20 and 30)
and draw the frame in bands to save GS memory; nothing there limits the width. GSM's forced 1080p writes SMODE1,
SYNCH and SYNCV directly and shows at most a 640x540 buffer (MAGH 2, MAGV 1). A refresh rate matched to the GBA's
59.7275 Hz is written up as an option in the planning doc, not planned.

## Step 71: the ELF alone, as it will run from a USB drive; a null animation pointer (2026-11-27)

**Check.** The ELF copied to an empty folder and run in PCSX2 with its host filesystem off (`HostFs = false`, the
nearest thing to the console with no IOP host driver): it boots (ROM inside the ELF, segment at 0x01000000), the pads
open (rom0:XSIO2MAN/XPADMAN: both ports), `host:` opens fail quickly and are logged ("save: not found, starting
empty", "can't write"; the replay scripts and lag file are simply absent). Saves don't persist without the host
files (a memory card file is still to do).

**The bug.** Left idle on "Choose a file" (every replay pressed through it, so none sat there), PCSX2 logged "TLB Miss"
loads of addresses 0-0x11 from `gs_sub_08003870`, the animation step (GetNextFrame / FrameNeedsUpdate). The three
entities the screen creates (kind 06 3B, animation set 0x4F) reach FrameNeedsUpdate with `unk24` = 0, about 90 frames
after they appear, and read their frame data from the GBA's BIOS area. mGBA does the same (their `unk24` ends as
0xFFFFE004 after the garbage read): harmless on a GBA (open bus), but a real PS2 faults on it, so the ELF would have
crashed within seconds of reaching the file select. (PCSX2 stops logging after 50 lines: the later bursts were hidden.)

**Fix.** tools/gstate2c.py patches that one function's output: a frame-data pointer outside 0x02000000-0x0DFFFFFF reads
`ps2_openbus` (8 zero bytes, src/ps2/io.c) instead. The generated sources are regenerated with
`make NONMATCHING=1 AUTO_C=1 src/rom1.o` (the PS2 Makefile doesn't watch the generator). The same idle run for 90 s
(5400 frames): 0 TLB Misses. `make compare`: OK. Zeros differ from the GBA's open bus values (frame 0 instead of
garbage): those entities only run an animation counter.

## Step 72: a black screen on the console, with no log: colour stages (2026-11-30)

The first console test (the ELF from a USB drive, one pad) showed a black screen. No serial adapter and no network
means no log, so the state has to be on the TV. The HAL port solved the same problem in October (libetc_ps2.c:
`PMODE = 4` switches both read circuits off and `BGCOLOR` then fills the screen), so this reuses it:
- Always: `ps2_color()` (frame.c). A crash (crash.c) is red, `ps2_fatal` magenta.
- `HW_DIAG=1` (Makefile.ps2): main.c shows start-up progress as solid colours held 0.6 s each (a stall leaves the last
  one up): red main entered, yellow TLB mapped, green glue, blue video mode set (the 720p signal is working if this is
  seen), cyan input, magenta saves, white threads and shared world; then PMODE goes back to gsKit's 0x8046 (read from
  gsKit_init_screen's disassembly) and the picture comes on. In the loop the clear is dark blue instead of black (frames
  are presented even if nothing is drawn) and a 12 px square at the top right blinks white/red every 30 frames (the
  main loop is alive; it stops if the game thread stalls).
Checked in PCSX2 (HostFs off, empty folder): stages take 4.5 s to the video init, frame 1 at 7 s, then the file select
in the top-left cell, blue elsewhere and the blinking square. PCSX2 doesn't show the colour stages in its screenshots.
`build/ps2/zeldaalttp_diag.elf` is that build; `zeldaalttp.elf` is the normal one (with the crash colours).
How to read the result:
- black from the start: the ELF didn't start (loader); red then black: stopped in the TLB mapping (a magenta/red screen
  instead means a fatal/crash there); colours up to green then black: the 720p mode isn't displayed (cable, TV);
  a colour that stays: a stall in the next step; blue background and no square: presents never started; square
  blinking: the loop runs.

## Step 73: first run on the console, over the network (2026-11-30)

The USB-stick ELF gave a black screen, then (HW_DIAG) a red one: no log, so a crash and a stall looked alike. Two changes
got it going:

- **Remote tooling** (`./build-and-deploy`, `NET_LOG=1`): the ELF goes on a disc image (HAL `mkiso.py`, SYSTEM.CNF
  BOOT2 = cdrom0:\ZELDA.ELF;1), `~/ps2serve/zelda_ps2.iso` links to it, and the HAL's UDPFS server serves it to Neutrino
  (`build/ps2/usb/neutrino_zelda`, default_dvd = udpfs:zelda_ps2.iso). `ps2_log` also copies into a ring that a thread of
  its own writes to fd 1 (the IOP tty, which ministack sends as UDP to the HAL's log receiver: `~/ps2serve/ps2.log`).
  First version logged nothing: that thread is behind `main`, which busy-waited (the HW_DIAG stages and the crash blink
  now sleep).
- **Crashes found in the log, one per run** (PCSX2 tolerates all of these, a real EE faults): instance copies addressed
  through kseg0 (0x81900000: now plain 0x01900000); BIOS CpuSet with an odd source (now aligned like the GBA BIOS);
  full-width bitfields (`u16 x : 16` at an odd byte offset: `tools/ps2/struct_align.py` makes them packed members).
  The last one was also a wrong-offset bug: the old MIPS code wrote byte 7, the ARM original writes halfword 8.

State: 8 Links in one stage run on the console at 720p, laggy as expected (the log's cost lines show the EE at about
1.1M of 4.9M cycles per frame for rendering). The debug GS readbacks (`host:/frame_p0_*_gs.ppm`, failing opens) still
run there.

## Step 74: why the 8-player stage runs at 15 fps (2026-12-01)

Reproduced in PCSX2 (OpenGL), no console needed. **Reaching the stage:** the old two-player session replay can't (its
lobby needs a real link partner); a short script does it in one-world mode: name entry (Down x5, Right x3, A on END),
file A, Right to Four Swords, then A pulses every 40 game frames through the Multi-Pak message and the story intro to the
first stage (about 4.5 minutes of wall time). The script is written for mGBA first (`tools/mgba_run --players 1
--shot`, quick to iterate), then converted with `--gameframes` and `tools/ps2/to_gameframes.py` into
`build/ps2/replay_p1.inputs` and `replay.lag`. (A first wrong turn: `--shot` frames show the menus, but past the Multi-Pak
message mGBA needs real link partners, so the rest is only testable on the PS2 side.)

**Result (the console's numbers reproduce):** before the stage 60 fps; in the shared 8-player world a steady 15 fps, one
frame per four VBlanks. Per frame, EE cycles (budget 4.9 M): rendering 11.7 M, game 3.3 M. (A dump hack I turned on while
testing showed 9.9 M "game" in the windows it fired in, and an early reading of the console's cost lines made it look like a
stage-load spike: neither; the 15 fps is steady.) The new log lines split the rendering: tile upload convert 2.3 M,
upload send 0.12 M, draw-list build 9.0 M, draw send and wait 0.17 M. Of the draw build **backgrounds are 8.2 M and sprites
0.4 M**. So the GS is not the limit: the EE spends the time building one textured-sprite packet per 8x8 background tile,
about 5,000 tiles a screen for the wide view, on each of the 8 screens (each screen's draw also reconverts and resends the
96 KB tile set).

**Options (not done):** (1) skip the tile-set upload and conversion when the tiles and palettes are unchanged since the
last screen (about 2.4 M, small change). (2) Cut the per-tile cost (about 200 cycles: fixed-point xyz and TEX0 hoisted per
row; maybe half of 8.2 M). (3) Build each room layer's tile packets once per frame in room coordinates and send them for
every screen with only GS XYOFFSET and the scissor changed (about 7 M saved; the visible-tile ranges and the blending,
window and room-check paths in `gsrender.c` need care). (4) the game's own 3.3 M per frame: not looked at.

## Step 75: cheaper uploads and background tiles, 15 to 30 fps (2026-12-02)

Step 74's options 1 and 2, in `src/ps2/gsrender.c`.

**Upload:** a copy of what the GS holds (96 KB) is kept; each row of 32 tiles (1 KB) is compared with VRAM and only changed
rows are converted and sent, as runs. Finer than skipping the whole upload, so one animated tile doesn't cost 96 KB.

**Backgrounds:** `draw_bg` writes its own packet: x positions per column, y per row, TEX0 per palette, UVs as additions,
room pointers per row, one GIF tag, the packet pointer in a local. `tex_rect` is now the sprites' only.

**Check:** a temporary build ran the old and new loops on every call and compared the packets: 230,000 calls up to and in
the stage, none differed (a first 300 s run ended before the stage because the check slows the game; 520 s reaches it).
Screenshot bursts of old and new in the stage show the same pictures; single screenshots had seemed to differ in the
portals, which animate through four frames. The pink shapes where two Links stand show in the old build too.

**Result (PCSX2, 8-player stage, per frame):** rendering 11.7 M to 5.55 M EE cycles (upload 2.44 M to 1.51 M, backgrounds
8.2 M to 2.9 M), game 3.3 M: steady 30 fps (was 15). Not yet run on the console.

**Left:** most of the 1.48 M upload figure is the comparison itself (192 KB read per screen, 8 screens); option 3 (shared
room draw lists) and the game's 3.3 M. 60 fps needs the whole frame under 4.9 M.

## Step 76: shared room strips (2026-12-02)

Step 74's option 3, in `src/ps2/gsrender.c` (`draw_room`). With the world shared, the room layers are drawn from strips:
16 tiles of one room row as a GS packet in room coordinates, built the first time any screen needs it in a frame. A screen
sets XYOFFSET to its camera and splices the strips it sees into its draw list, which then goes out as a DMA source chain
of references (nothing copied); the scissor clips the overhang. A few room cells are per player (`overlay_ranges.h`, top
layer from 0x208EC), so a strip keeps its 8 metatile numbers and is rebuilt for a screen whose room differs. The old loop
still draws everything else: blending, scaled screens, separate instances, BG0 and BG3.

**Tried and failed:** the strips (1.6 MB) first as a static array: the program's memory then ended at 0x010E8600, past
the ROM at 0x01000000, and the link said nothing. Caught with `nm` before running. The strips are now in plain RAM at
0x01D80000 (`tlb.c`'s layout), and `ps2.ld` asserts `_end < 0x00F00000`.

**Check:** a temporary build drew every 97th screen, read it back from the GS, drew it again without strips and compared:
740 checks, 570 of them with strips, no pixel differed.

**Result (PCSX2, 8-player stage, per frame):** rendering 5.55 M to 4.51 M EE cycles (backgrounds 2.9 M to 1.7 M), game
3.3 M: 7.8 M, still 30 fps. 60 fps needs 4.9 M: the upload comparison (1.5 M) and the game's 3.3 M are now the largest
parts. Not yet run on the console.

## Step 77: 128-bit compare and swap copies; the game's 3.3 M split up (2026-12-02)

**Profile** (temporary counters in `shared.c`, 8-player stage, EE cycles per frame): of the game's 3.3 M, the 8 per-player
memory swaps 0.90 M, redrawing the entities for the 7 other views 0.79 M, their sprite lists 0.38 M, the rest of the view
passes 0.09 M, leaving about 1.15 M for the world update and everything else.

**Change:** the tile rows are compared (`gsrender.c` `row_changed`) and the overlay ranges copied (`shared.c` `copy`) 16
bytes at a time with `lq`/`pxor`/`sq`. A temporary build checked each with `memcmp`: 16.5 M copies none wrong, 74,000
uploads none stale. PCSX2 runs for screenshots now pass `--set "AspectRatio=16:9"` (the default saved 720p frames as 4:3).

**Result (PCSX2):** upload 1.49 M to 0.69 M, swaps 0.90 M to 0.45 M; rendering 3.73 M, game 2.86 M: 6.59 M, still 30 fps
(60 needs 4.9 M). PCSX2 does not model the EE's data cache, so the console may differ for memory-bound parts like these.
Not yet run on the console.

## Step 78: Switch port, first look (2026-12-02)

The user moved on to the Switch port. Measured what a 64-bit build breaks (host GCC, syntax only) and checked GitHub for
devkitPro: results and a second approach (run translated code) in the planning doc's Switch section. Nothing built yet.

## Step 79: translating the whole ROM for a 64-bit host (2026-12-02)

`tools/switch/check.sh OUTDIR TRACE.gz...`: `rom2c.py` feeds `gstate2c.py`'s decoder the matching ROM's bytes and the
ELF's function list (no relocations: every address is a number); `rt.h`/`rt.c` map memory through `tr_check.c`'s model.
Result: ; 64-bit build links. Traces: `mgba_run --players 2 --start recordings/session1 ... --trace` (44,522
frames, 24 minutes, 269 MB; copy the folder first).

Replay of 1,439 calls: first 1,340 ok, 5 differ, 94 skipped. **Fixes:** `gstate2c`'s "jumps into Thumb code in RAM" check
rejected 373 functions that only name odd RAM data addresses (off for this translator); entry points at the ELF's labels,
then at every code address a ROM word names. Now 1,409 ok, 5 differ, 25 skipped. The 5: the game computes an angle to a
null object, reading address 0 (BIOS open bus on hardware, zeros in the checker). Skipped: 14 need SWI 0x0F
(ObjAffineSet) in the checker, 6 call code copied to IWRAM, 5 jump to 0x081339C8 or 0x08137B00 (not looked at).

**Memory:** during the first label rebuild the OS out-of-memory killer took down the IDE. That build peaked at 1.3 GB under
its own limit; the IDE's group had peaked at 12.2 GB. If it recurs: fewer parallel compiles, emulator runs under their own
limit, big files off the memory-backed /tmp.

## Step 80: the translated game boots on the PC (2026-12-02)

`tools/switch/boot.c` + `boot.sh OUTDIR` (after `check.sh OUTDIR`): one player, no sound, the PS2 port's BIOS calls, DMA,
EEPROM, VBlank/VCount handlers and the four ARM routines rewritten against a GBA memory of its own; mGBA's software
renderer. Input scripts and frame numbers as on the PS2 (`tools/ps2/to_gameframes.py`).

**Result:** `recordings/intro.inputs`: game frames 100, 300, 500, 700, 890 equal mGBA's pictures (5 bits a channel), logos
to game select. 0.15 ms a frame on the PC (game 0.04, drawing 0.11): menus only, so no measure of gameplay speed.
**Tried:** one fix, the EEPROM's ready bit (read at 0x0D000000), without which it waited forever.

**Not reached:** gameplay. `tools/fs_walk.inputs` goes on into A Link to the Past, which waits on an interrupt flag rather
than the BIOS call that ends a frame here (the PS2 port has the same limit). Four Swords needs a linked second player.

## Step 81: two linked players in the translated game, through the recorded session (2026-12-02)

`boot.c --players 2`: a GBA memory and a coroutine per player, the PS2's link exchange (`link.c`) and frame order. Runs the
Four-Swords-only ROM (`recordings/fs_only.gba`; the host maps its one added menu function) with the code translated from
the full ROM. Inputs: `tests/intro_linked.inputs` up to frame 1600, then `recordings/session1/inputs0/1` plus 1600, both
converted to game frames with `tools/ps2/to_gameframes.py` (as the PS2 runs did).

**Result:** lobby, stage map, stage and play. Compared with mGBA for both players: menus and lobby 14 of 16 frames
identical (frame 1300, clouds clearing: 305 pixels); frames 2000-7700: 13 of 14 identical (one: 2 pixels); frames
10000-40000: 12 of 14 identical, frame 40000 differs by 30 and 16 pixels. Causes of the differing pixels not looked at.
**Speed on the PC:** 0.37 ms a frame for two players over 40,001 frames (game 0.16, mGBA's renderer 0.21). Not measured on
an ARM CPU; no sound.

## Step 82: the port's changed game code, translated (2026-12-02)

`tools/switch/portrom.py OUT` (after `make compare`): the original objects relinked with `tools/ps2/moved.py`'s arrays at
0x04001000 and the per-player pointer tables with room for 8 at 0x087F0000 (layout unchanged, 575 words differ); the 8
functions whose C differs in the port (`AS_PLAYER`, `C80_PLAYER` in `fs_game.c`; `sub_08012824` in `file_select.c`)
compiled with `-DPLATFORM_SWITCH` by agbcc and linked into unused ROM space with every reference going to the original.
Then `rom2c.py OUT2 OUT` (each original replaced by the copy), compile `code*.c` and `table.c` as `check.sh` does, and
`boot.sh OUT2`; run `boot OUT/port.gba`.

**Tried:** the linker's veneers (the copies are further than a Thumb `bl` reaches) are looked through by name, the hook
ones are named `__X_from_thumb`; the first Four-Swords-only patch used a wrong offset (0x427374 for 0x427334), so the game
entered A Link to the Past and looped.

**Result:** the recorded two-player session, 40,000 frames: the same pixel differences against mGBA as the unmodified
translation (18 of 20 compared frames identical; 30 and 16 pixels at frame 40,000). 0.38 ms a frame. This exercises the
moved memory, not the new behaviour of the 8 functions: `AS_PLAYER` is only "is it me?" here.

**Not done:** the shared world, 8 players and the wide view are platform code (`src/ps2/shared.c`, `video.c`), written
against mapped GBA addresses with native pointers; the PC host needs them rewritten with its memory accessors.

## Step 83: the shared world and 8 players in the PC host (2026-12-02)

`tools/switch/shared.h` is `src/ps2/shared.c` (ONE_WORLD) against `boot.c`'s memory: overlay swaps, the view pass, the
entity draw watch (`rt.h`'s `GSTATE_TRACE`), entering with players 5-8's records, and `AS_PLAYER`. Run:
`boot OUT/port.gba N --players 8 --one-world 1 --inputs0 build/ps2/replay_p1.inputs --lag build/ps2/replay.lag`.

**Three bugs of the host's own,** each ending in the game's "communication error" three frames after entering:
- `gUnknown_03000FF8` (the packet buffer) lies in a moved range: its address is now 0x040015D8, not the old one.
- the serial handler read SIOCNT through the status-bit read instead of the raw register, as `link.c` does.
- the status read put `ID << 4` in SIOCNT: IDs 4-7 set bit 6, the error flag. `src/ps2/io.c`/`link.c` have the same
  expression; there the reader is hand-written C, which reads the register raw. Not changed; check before relying on it.
Also: after editing `rt.h`, every `code*.c` must be recompiled (the entity watch silently recorded nothing).

**Result:** 8 players enter the shared world at frame 16532 and stay to the end of the run (26,000 frames); eight screens,
each with its own camera. The 2-player replay is unchanged against mGBA. **Speed on the PC:** 0.69 ms a frame with 8
players over the whole run (game 0.26, drawing 0.43; the run includes the one-player menus). The stage replay barely moves
player 1 and gives players 2-8 no input, so their movement is untested.

## Step 84: first Switch build (2026-12-02)

devkitPro installed by the user (the browser download; `wget` got a 403 from `apt.devkitpro.org`). `tools/switch/nx.h` is
`boot.c`'s Switch side: each game in a thread of its own handed the turn by semaphores, two screens at 2x side by side,
two controllers (ZR: controller 1 drives player 2), saves and a log in `sdmc:/switch/fourswords/`.
`tools/switch/build.sh OUT` does everything from a `make compare` tree and writes `build/switch/fourswords.nro`;
`OUT/port/port.gba` is the ROM image it reads on the SD card. Neither is ever committed.

**Tried:** libnx's 64-bit types are `long`, `auto.h`'s `long long` (renamed around `<switch.h>`).
**State:** it compiles and links; **not run on anything yet** (no emulator on the VM). The PC host after the change
matches mGBA in the 8 frames compared (2 players, frames 1000-10000).

## Step 85: the Switch build runs in Eden (2026-12-02)

Eden 0.2.1, offscreen, with a private copy of its config. No decryption keys are needed for the `.nro` (answer No to the
prompt). **Tried:** Vulkan fails on the VM; OpenGL on the invisible display is `softpipe` or refuses; the **null renderer**
runs the program but shows nothing, so a temporary build wrote the framebuffer to `sdmc` files. **Result:** both players at
file select, side by side; 58-60 frames a second logged in Eden, drawing about 2 ms and game 0.5 ms a frame (emulator on a
PC: says nothing about the console). Saves written. No input was given, so nothing past file select ran.

**Two mistakes of the test setup:** the copied `qt-config.ini` holds absolute `sdmc_directory`/`nand_directory` paths, so
the first runs wrote into the user's real Eden folders (set all `*_directory` keys in the copy); and killing the AppImage
launcher left Eden running, seven copies and about 9 GB (start it with `setsid` and kill the process group).

## Step 86: first run on a real Switch; ZL drives both players (2026-12-02)

User's report from the console: the two-player build seems locked at 60 frames a second; a few stages all seemed to work
without obvious bugs, but obstacles needing both Links at once stopped one person's progress. Added at the user's
proposal: holding ZL makes controller 1 drive both players (ZR: player 2 only, as before).

## Step 87: Switch debug menu for the player count (2026-12-02)

Asked for by the user, a placeholder for the Switch's own controller screen: a text menu at start (`tools/switch/nx.h`,
2-8). Every count runs the shared world, as the PS2 build: player 1 works the menus (shown large), each player gets a view
in a stage (2: side by side; 3-4: 2x2; 5-8: 3x3 with the centre empty, 1.5x). This replaces the two separately linked
games of steps 84-86; only player 1's save is written now.

**Checks:** on the PC, 2, 3, 4, 5 and 8 players reach the shared stage (the stage adapts). In Eden, a temporary build that
picked 8 and replayed the input script: the shared stage and the 3x3 layout are right; 52-59 frames a second logged,
drawing 6.4 ms and game 2.1 ms a frame (emulator). The menu itself was not exercised (no button input there). Not run on
the console.

## Step 88: 8 players run at 45 fps on the console; screen output on its own core (2026-12-03)

The user's console log (step 87's build, 8 players): shared stage at a steady 45.0 frames a second, drawing 6.37 ms, game
2.86 ms a frame; menus 60. Those 9.2 ms leave about 13 of the 22.2 ms a frame untimed: not measured, but the screen output
was the untimed part (a division per scaled pixel, a 1280x720 clear every frame, libnx's linear-framebuffer conversion in
`framebufferEnd`, all on the game's core).

**Change (`tools/switch/nx.h`):** screen output runs in a thread on core 1 from a copy of the pictures; a table instead of
the divisions; the screen cleared only when the layout changes. The log now has "screen output" ms.
**Check:** Eden, temporary 8-player replay build: 3x3 layout right, no hang over 19,800 frames (screen output 2.5 ms there).
Not yet run on the console.
**If still short of 60:** the drawing (8 renders in turn) can be spread over cores 1 and 2.

## Step 89: audio, steps 1 and 2: mGBA reference recording; the sound driver runs in the host (2026-12-03)

User's design: only player 1's music, everyone's sound effects; panning by player position later.
**Reference:** `tools/mgba_run ... --wav FILE` records GBA 0 (32768 Hz stereo). The game is stereo: DirectSound A goes only
right and B only left (`SOUNDCNT_H` 0xA90E), and 48% of the intro's samples differ between the channels.
**Host:** the VCount handler that calls the m4a driver is no longer skipped; `boot.c` has a stand-in for the mixer
(`SoundMainRAM`, IWRAM 0x03006D18) that only does its exit (unlock, restore SoundMain's stack frame), and
`__umul3232H32`'s ARM half (0x081339C8, one of step 79's unexplained skips).
**Check against mGBA** (2 players, 8 checkpoints to frame 3890, player 1): 251 of 256 music-player comparisons identical;
5 differ in 2 bytes each of player 30's (the music) clock, tempo and fade counters; probably the VCount handler's timing
against the frame, to be rechecked with real samples. `SoundInfo` differs only in its two frame counters.
**Tried:** a first dump stopped after 12 players and "matched" only idle ones; the game has about 32, music on number 30.
**Not yet:** mixing (no sound comes out), tone and noise channels, output. The PS2 port is unchanged.

## Step 90: audio, step 3: the sample mixer in C (2026-12-03)

`tools/switch/mixer.h`: `SoundMainRAM` (1 KB of ARM and Thumb at ROM 0x08133A58, run from IWRAM 0x03006D18) in C,
from its disassembly: reverb or clear, then per channel the envelope, and the wave copied at fixed rate or resampled with
linear interpolation, into signed 8-bit right and left buffers. `boot --wav FILE` writes player 1's mixed samples.

**Check:** `mgba_run --trace` (new `--trace-from FRAME`) on `sub_081339D4`, replayed by the checker of step 79 with the
mixer in `rt.c` (return value ignored: it has none): 255 + 254 + 254 + 222 calls, all memory identical; 581 of them had
notes (looping, resampled and fixed-rate channels, decay, sustain, release, reverb). Not seen: attack ramps and echo.
**Tried:** the first 255 calls were all silent (the capture stops at 254-255 calls per function), so proved nothing.
Comparing the whole game's buffers: exact at many frames, off around loading pauses, where the host's music runs frames
ahead of or behind mGBA's (not the mixer, per the replay). Captures from frames 1700 and 3000 recorded no calls (not
looked into).
**Not yet:** the tone and noise channels, the output's timing (the driver's 9-block ring), Switch audio.

## Step 91: audio, step 4: the tone and noise channels (2026-12-03)

`tools/switch/psg.h`: the four Game Boy style channels, driven by the game's register writes (`tr_write`), generated at
48 kHz and added to the sampled channels (each held until the next, as the hardware does). `boot --wav` is now 48 kHz.
Written rather than borrowed from mGBA, whose version hangs on its event timing.
**Check against mGBA** (spectrograms, 2-player run to frame 3900; 1 s pieces, aligned within 3 s): similarity median 0.987,
worst tenth 0.82-0.87 before, 0.91 after. Moments with tones alone (6 quarter seconds): similarity 0.96; their level
against the sampled channels within 10% of mGBA's. **Tried:** a guessed level (tones 4:1 under the samples) was 1.7 times
too quiet; mGBA's source gives 7680 against 32768.
**Not checked:** each channel on its own (which of the four play in this run wasn't looked at); no band limiting.
**User's request, after Switch output:** an optional high-quality mixer (48 kHz, full precision), switchable.

## Step 92: audio: the chip's output stage, and each channel checked alone (2026-12-03)

The game sets `SOUNDBIAS` 0x4200 (8-bit output at 65,536 Hz). `mixer.h` now adds all channels at that rate in the chip's
units, limits to 10 bits and cuts to 8, as the hardware does (mGBA limits but doesn't cut), then averages down to 48 kHz
for the file, at mGBA's 16-bit scale (48 a unit; 64 before, the third too loud of step 91). `--mute MASK` in `boot` and
`mgba_run` (bits 0-3 the tone and noise channels, 4-5 sampled A and B).
**Result, each channel alone** (spectrograms to frame 3900): all six sound; level mGBA/ours 0.94-1.01, noise 0.87;
similarity 0.95-0.99, noise 0.79 per half second (what two different noise signals of one colour score) and 0.97 averaged
over time (ours a little weaker below 2 kHz: mGBA/ours 1.27-1.35; probably its filtering, not checked).
**Not checked:** against a real GBA (the user may record one later; the output circuit and speaker aren't modelled).

## Step 93: audio: the optional high-quality mix, and a song jukebox (2026-12-03)

`boot --hq 1` (`tools/switch/hq.h`): the game's mixer still runs and keeps the notes' state; before it plays a channel the
same stretch of the wave is rendered at 48 kHz in floating point (Catmull-Rom interpolation, volume ramped over the
frame, the same reverb at full precision, no 8-bit wrap), restarting from the game's state every frame; tone channels
generated at 4x and averaged. `boot --songs N,N,...` (one player) stops the music player and starts the next song every
900 frames from frame 600. Music is songs 400-441 or so of `gSongTable` (0x083C3BBC).
**Check** (9 songs, against the GBA-mode output): similarity 0.99 below 1 kHz, 0.98 to 2.5 kHz at the same level, 0.93 to
5 kHz (HQ 1.18x: linear interpolation droops there); above 5.3 kHz HQ has 0.62x the energy (fewer resampling images).
Whether it sounds better is for the user's ear.
**Tried:** the jukebox first used 0x083C3E34 as the song table (79 entries late; `tools/m4a_samples.py`'s default), so
the starts did nothing visible and the first "many songs" recording was mostly the title music.

## Step 94: audio on the Switch, player 1's sound; the shared world fixed (2026-12-03)

`nx.h`: audout, one buffer a frame, each frame's 803.6 samples fitted to 60 frames a second with a small correction to
keep about 3 buffers queued. Menu: X chooses GBA or high-quality mix; X during play switches. Only player 1's own driver
run is output (`P1_SOUND`).
**Bug found, from step 89:** with the driver enabled, each view pass ran it again with the viewer's bytes in place, and
the shared world hung on entering a stage. Not retested after step 89: rerun the 8-player replay after any host change.
Now view passes skip the driver, as before step 89.
**Check:** 2 and 8 players run 26,000 frames with `--wav` (436 s of sound); the 2-player linked output is unchanged bit
for bit. Eden (muted, temporary 8-player replay build): shared stage reached, no hang; the audio queue ran empty once
and about 3% of frames' sound was dropped for a full queue (the emulator's consumption rate, or the correction being too
small: see the console's log). Not run on the console.
**Next (part 2):** other players' sound effects; their drivers don't run now.

## Step 95: DSi sound, first investigation: a prototype player for its music (2026-12-03)

`tools/dsi_music.py ROM OUT.wav SONG:SECONDS...` renders the DSi version's sequences (`SDAT`: SSEQ, SBNK, SWAR) from the
user's own `reference/dsi/fsae.app`, in Python at 48 kHz. **Result:** songs 400-441 are the GBA's numbers; the nine
jukebox songs line up with the GBA mix in time (offset 0.0-0.1 s) with pitch-class similarity 0.72-0.90 (433: 0.55, not
looked into). The 32 instrument waves the music uses: median sample rate 32.7 kHz (GBA about 10.5 kHz), content up to a
median 7.2 kHz (quartiles 4.1-13.9): richer for some instruments, not all. Not done in the prototype: vibrato (used, 14
commands), reverb, whatever the DSi game's code adds; one instrument missing (bank 1, program 126, 5 notes across all
songs). Not compared with a DSi or an emulator, so the prototype's own accuracy is unchecked. Sound effects not tried.

## Step 96: the DSi music in the port (2026-12-03)

User: worth building in. `tools/switch/dsi.h` is the step 95 player in C, plus vibrato; `boot --dsi reference/dsi/fsae.app`,
on the Switch `fsae.app` next to `port.gba` (X cycles GBA / high quality / DSi music; DSi mixes effects as high quality).
It follows the GBA music players that carry songs 400-441 (1, 2, 30, 31; one DSi sequence each): song, restart, pause,
stop, fade-out, tempo; their channels are silenced in the mixer, effects stay.
**Check** (9 jukebox songs against the prototype): spectrogram similarity 0.87-0.99; 2 and 8 players with `--dsi` run
(8: to frame 24,000 in the shared world, 2 clipped samples). Level 0.7 of the raw player, 0.8-1.55 of the GBA-HQ per song.
**Found:** only player 1 was followed at first (425 plays on player 31); 32 voices ran out in song 433 (now 64, the
quietest fading note reused); songs 421 and 422 have volume 0 in the DSi's table (played at 100: the DSi game presumably
raises them; when it does isn't known).
**Not done:** the game's per-track changes to a song; vibrato's depth is estimated; pause, fade and tempo following are
untested (the runs didn't trigger them); no DSi emulator comparison; not run on a Switch or Eden with `fsae.app`.

## Step 97: eight Links moving: a random-input test; two bugs of the more-than-4 work (2026-12-03)

User: in some maps players 5-8 spawn where they can't get out; part of making maps work with more than 4 players.
`boot --mash SEED [--together 1]`: in the shared world every player gets random keys (no Start/Select), and each Link's
reach is reported at the end.

**Found and fixed:**
- Players 5-8 were placed from the wrong fields: `try_enter` read `Entity` +0x2E and +0x32 as x and y; the pixel x and y
  are at +0x32 and +0x36. Player 5 was created at (24, 488) instead of (504, 824). Fixed in `src/ps2/shared.c` and
  `tools/switch/shared.h` (PS2 compiles; not run).
- Players 5-8 got no input at all, on either port (the game's link carries four players' keys; "the link exchange to 8"
  was still open). Switch host: their held and newly pressed keys go straight into the game's tables (moved to
  0x04001580/0x04001590) before the world's frame. **The PS2 port still lacks this.** The player menu and ZL help text
  had implied controllers 5-8 worked.
**Check:** 8 players (six seeds, one a repeat of the first run), 5, 3 and 2, 120,000 frames each (first stage): no crash,
hang or leaving the stage; every Link moved. One seed logged reads of 0xFFFFFFE0 from `sub_080608F8` (it can delete its
object and go on using it; probably the original's own, not checked on mGBA).
**Left:** whether tile-right-of-player-(n-4) is inside a wall in other maps (only the first stage was reachable); keys
for 5-8 arrive without the link's delay; their sprites and colours are still wrong; items, damage, room changes untested.

## Step 98: start tiles for players 5-8 that can be reached (2026-12-03)

**Measured first:** players 5-8's keys (step 97) reach the game 2 frames before players 1-4's (33 ms): a button held from
one frame shows in the game's table that frame for 5-8, two frames later for 1-4 (the link's way). Not changed.
`src/ps2/start_tile.h`, used by both ports: from player (n - 4)'s tile, a search over tiles whose collision byte is 0 in
both map layers (+0x2004; the first stage's walls and pillars read 0x0F), nearest free one (at most 64 tiles looked at),
else the partner's own tile. Before: always one tile to the right, wall or not.
**Check:** `tools/switch/start_tile_test.c` (walls, an occupied tile, walled in); first stage: tiles 31, 33, 29, 35, as
before, and all eight move. PS2 compiles; not run.
**Open:** other maps untested (the script only reaches the first stage); pits and water read as open; Links 5-8 are only
placed when the shared world starts, not by the game's own placing at later area changes (`sub_080128EC` places
`gUnknown_03006C80.unk0` = 4 players), which may be another source of the stranded Links the user saw.

## Step 99: shared world: every player's buttons without the link's delay (2026-12-03)

`sub_08037750` takes the keys from the link's ring 2 frames back. `PORT_KEYS()` (`include/variables.h`; empty in the
matching build, `make compare` OK) at its end and in `sub_0803DD94` lets the ports write this frame's buttons of all
players into the tables, in the shared world only (linked games stay on the link). The world frame computes them; view
passes, which run the same update, write the same values. Both functions are added to `portrom.py`'s replaced ones
(10 now). This replaces step 97's separate writing for players 5-8, and covers the PS2 too (compiles, not run).
**Check:** a button held from a world frame is in the table that frame for all 8, newly pressed once; players 1 and 3
pause and unpause; 80,000-frame random runs (8, 8 together, 2 players) without problems; linked 2-player output
unchanged. **Limit:** Start from players 5-8 does nothing (the game's pause checks four players).
**Left:** the delay from drawing and display, not measured.

The Switch program now checks that `port.gba` on the card is the one its code was translated from (a word sum put in at
build time) and says so if not; `nro.sh` copies the matching `port.gba` next to the `.nro`. Step 99 changed `port.gba`,
so both files must be copied. In Eden the program starts and runs; neither the check's message nor its passing was
observed (no picture or early log there).

## Step 100: pause for eight, a Quit regression, the controller screen (2026-12-03)

- **Quit was broken since the input hook** (step 99): the pause menu told the other GBAs "quit" by holding all four
  directions in the pauser's sent keys, which PORT_KEYS replaces with real buttons. The shared world now takes the
  choice from the pauser's own cursor byte (`sub_0802DB24`).
- **Pause for players 5-8** needed four things: the Start query (`sub_0803781C`), the menu opener (`sub_0802D9A8`:
  `gUnknown_03006C80.unk0` is 4 with eight players), the pauser number masked with 7 not 3 (`DB24`, `DC2C`), and the
  "menu open" bit 0x400, which the link only carries for players 1-4 (PORT_KEYS takes theirs from `gUnknown_02000010`).
- Tripped on: `MAX_PLAYERS` is 8 only for PS2; C replacing asm functions must be under `#ifdef NONMATCHING` or the PS2
  link has two definitions; `make NONMATCHING=1 AUTO_C=1 objects` leaves objects that `portrom.py` can't link
  (`touch src/*.c src/lttp/*.c; make compare` restores them).
- Tested on the PC host: players 1, 5 and 8 of 8 pause, Continue resumes, Quit leaves the stage (`--inputs1..7`).
- Switch log: players, stage or menus, late frames, longest frame; sound gaps per 10 s instead of totals.
- Switch start screen: A opens the system controller screen (hidLaShowControllerSupport); the typed player count stays
  for testing (Y). Compiles; not run on a Switch.
- State: Switch and PS2 build, `make compare` OK; PS2 not run.

## Step 101: hardware test: controller screen crash, players 5-8 collide (2026-12-03)

- User on hardware: the controller screen crashed the program and the system; removed from the menu until there is a
  crash report. Players 5-8 didn't collide with 1-4; DSi music doesn't sound right; wants all areas open for a file
  named ZELDA (not done yet).
- Collision cause: `sub_0803E114` resets each Link's hit flags and timers for `unk0` (4) players, so 5-8's stayed set
  after the first hit. Also their collision mask came from past a 4-entry table (0x08004FC8): they now take the kind
  and mask of players 1-4 in the collision routine.
- Tried and not enough: substituting kind/mask only inside the overlap test; the mask fix alone.
- Tripped on: `fs_game`'s Switch copy is compiled without NONMATCHING, so the C needs `|| defined(PLATFORM_SWITCH)`.
- Tested on the PC host: players 5 and 4 walking into the row push Links 1-4 and 5-8. PS2 builds, not run.
- ZELDA unlock notes: progress is `gUnknown_0200B250[file].unk0` (header name at +8); `sub_08010E04` works out the open
  areas (bits 0x10-0x80). The test inputs can't reach area select (quitting the tutorial restarts it).

## Step 102: The system screen crash was SaltyNX; the controller screen is back (2026-12-03)

The crash was in the console's setup, not the port. Every system screen opened from homebrew (running over a game)
crashed: the controller screen, the keyboard, a keyboard-only test program, and Checkpoint, a widely used app.
No crash report was written. Booting with `atmosphere/contents` and `atmosphere/exefs_patches` renamed fixed it;
restoring both with only SaltyNX's `boot2.flag` renamed (`contents/0000000000534C56/flags`) kept it fixed. With
SaltyNX off, the plain call, both `ForSystem` variants and the keyboard all returned.

The start menu opens the controller screen again (A), now with `hidLaShowControllerSupportForSystem(..., false)`;
Y still starts with the D-pad's count. The `APPLET_DIAG` code is removed. Built; not yet run on the console.

## Step 103: players 1-4 can lift players 5-8 (2026-12-03)

- User on hardware: the controller screen works, pause-menu Quit works, 5-8 collide; 5-8 could lift 1-4, but not the
  other way round (R lifts, R again throws). A full save (GameShark `.sps`, each 8-byte block reversed to make `pN.sav`)
  opens every area.
- Found with a gdb watchpoint on the lifted Link's state byte (entity +0x14), then reading the callers:
  `sub_080078EC`, which looks for the Link to lift, counts players 3..0. Its pointer table already has 8 entries.
  `portrom.py` patches the `movs r3, #3` at 0x080078EC to 7.
- Tested on the PC host (8 players): 1 lifts 7 and releases, 4 lifts 8, 6 still lifts 4. Not yet run on the console.
- The PS2 build has the same limit (not patched).

## Step 104: DSi music without sample interpolation (2026-12-04)

The DSi music's midrange didn't sound like the DSi. The DS sound hardware plays samples without interpolation, so
`dsi.h` and `dsi_music.py` now take the nearest earlier sample instead of Catmull-Rom. Built; the user hasn't listened
yet, so whether it closes the difference is open. A melonDS build with logging, to compare against, waits on its
build dependencies.

## Step 105: Switch screen scaling (2026-12-04)

The picture was scaled by nearest neighbour, uneven at 720p and 1080p. `tools/switch/scale.h` does sharp bilinear:
enlarge by a whole number (at least 2), then bilinear to the final size. Screens are centred with black separator lines
(3 px at 720p, 4 px at 1080p). `scale_test.c` checks it on the PC (passes). Expanded views are set aside for now. Not
yet run on the console: handheld, TV, docking mid-stage, 1080p speed with many players.

## Step 106: Switch controls (2026-12-04)

- Y and X also act as B and A, ZL and ZR as L and R.
- Controller 1's ZR (drive player 2) and ZL (drive everyone) now work only when one controller is connected, and
  controller 1 keeps its own L/R and X (sound switch) jobs as well. Driven players don't get the held trigger as L/R.
- A single Joy-Con is read sideways: stick as held; right/top = A, bottom/left = B; SL/SR = L/R; - or + = Start; stick
  click = Select (shows or hides the off-screen player arrows). No debug controls on it. The controller screen is told
  the Joy-Cons are held horizontally; the text menu also starts on -.
- Built; not run in Eden or on the console.

## Step 107: the DSi levels, what they use that the GBA lacks (2026-12-04)

Following step 23, read the 18 new stages' descriptors and object lists (8-byte records, `object_subtypes.py`) and
compared their (type, subtype) pairs with those in all GBA stage and sub-room lists.

- None of the 18 has sub-room slots (descriptor [2] = 0), so no DSi sub-room data is needed.
- None has a per-room code hook (layer table entry 7, a function pointer on the GBA) or entry 6.
- 52 object kinds are used; 45 also appear in GBA lists. The other 7: (3,0), (3,7), (3,25), (6,111), (6,112),
  (6,113), (6,115). The GBA's type 6 handler table has 108 entries, so 111-115 are new code. The type 3 ones weren't
  checked against the GBA's handlers.
- Stages 127, 136 and 138 use no new kinds: the first ones to try. This only compares kinds; parameters of shared
  kinds may differ in meaning.
- Plan in `DSi Levels and Resolution.md`. Nothing implemented.

## Step 108: a DSi stage playing in the port (2026-12-04)

`tools/switch/dsi_level.h` rewrites one new stage from the user's `fsae.app` as GBA data at load time, in the unused
space from 0x08800000: map and tileset records (decompressed), palettes as plain copies into `gPaletteBuf2`, and the
stage's data block. No game code changes. PC host: `boot ... --dsi-level 127:reference/dsi/fsae.app`. Switch: a
`dsi_level.txt` holding the number, with `fsae.app`, in `sdmc:/switch/fourswords/`.

**Tried and wrong:**
- Replacing only the four ordinary stage pools: the screenshots looked like a stage but were the GBA's room before the
  first stage (pool 5, entry 0). Identical pictures for 127 and 136 gave it away. That entry is replaced too.
- Copying 8 layer-table entries and each list by its format: crash in `sub_08026ACC`, which takes a list by an index
  past 7. The table runs up to entry 0's list (29 words in stage 127, 50 in 138); some words are values, not pointers.
  The whole data block is now copied and its pointers shifted.

**Result (PC, 4 players, random input):** 127, 130, 135, 136 and 138 start and run 30,000 frames; 127, 136 and 138
also 80,000, with no bad memory reads and the stage left by its exit. The other 13 stop at frame 16450, creating objects
(from 0x0804C1C8 or so) the GBA has no code for. Not run on the Switch; no stage played through by a person; objects not
compared with the DSi's behaviour. Step 107's survey read only lists 0 and 1, so the further lists may name more new
kinds.

## Step 109: the Anniversary Edition's new objects (2026-12-04)

- Watched the DSi game in melonDS (method in `DSi Levels and Resolution.md`): 115 is a moving platform. The melonDS
  GDB stub's log filled `/tmp` (5 GB) before output was discarded.
- Read the DSi object table (0x020D8598): 111-113 share subtype 9's handler (the enemy wave), 115 shares 22's, and their
  property rows equal those. The code tells them apart only for sound and music (112, 113 start silently; 111, 112 end
  silently and leave the music; 113 ends the battle music). 115 skips one call at its start that 22 makes.
- Ported: `DoObjectEntity` maps the numbers to 9 and 22 (also around `sub_0804C200`); `sub_08026B80` and
  `sub_08026C50` have the sound differences. `make compare` OK. Recompiling `sub_0804C200` itself failed in rom2c (it
  calls `sub_08008DD8`, not marked as a function), so it stays original.
- Not ported: the DSi's count of running waves for subtype 9 (when the battle music stops).
- PC, 4 players, random input, 30,000 frames: stages 123-139 run. 140 stops at frame 16525 (player entity, state 3,1,
  null handler); cause not looked into. Sounds not listened to; not run on the Switch.

## Step 110: DSi stages use their own tile type tables (2026-12-04)

- Stage 140 crashed as it started: Links on the start pads fell. Compared the layer buffers of the DSi game (read from
  melonDS's process memory; its GDB stub drops large reads) with the port's: maps, types and metatiles identical,
  collision different.
- The Anniversary Edition's per-type tables are `zeldat.bin` entry 639 (collision, 6773 bytes; agrees with the running
  game on all 596 types checked, the GBA's `gUnknown_0814AB24` on 542) and entry 638 (u16, replaces
  `gUnknown_08147900 + 0x1C`; 3827 of 6404 entries equal the GBA's). `dsi_level.h` now loads both. 140 runs.
- PC, 4 players, random input: 17 of 18 run 30,000 frames. 128 now stops after about 500 to 1,600 frames of play, in the
  floor-behaviour path (`port()` calling into game code, then `sub_0804C8A8`; null code address). Not diagnosed; the
  same path may be reachable in GBA stages. `dsi_zelmap.py --png` draws stage 140 with stripes (the tool's gap).

## Step 111: DSi stage 128 and a stack bug in the original game (2026-12-04)

- Symptom: stage 128 stopped with `no code at 00000000`, just after `RAM code at 030010d0 skipped` (030010d0 is an
  entity slot, so something had jumped into data).
- Method: gdb with a hardware watchpoint on `sFrame`, then a logging breakpoint on `gstate_run` from the failing frame
  (a conditional breakpoint on `gstate_run` for the whole run is too slow). A dump of the entity list through `tr_ptr`.
- Cause: `sub_080024AC` pushes `r0, r1`, then `r0`, and calls `sub_080123E8` for a slot for its effect object. With no
  free slot it pops one word and branches to `sub_08002530`, leaving two. The handler's final `pop {pc}` then jumps to
  the Link. This is in the GBA game's code.
- Fix (`portrom.py`): that `beq` goes to the `pop {r0, r1}` just before its old target (byte at 0x24DA, 29 -> 28).
  The Link's y, moved by 3 before the call, is still not moved back on that path.
- All 116 slots were taken: 38 of them by this effect, and the stage already used 67-81 before the first one. Not
  diagnosed: whether the effects should have been freed sooner. While the list is full, other new objects don't appear.
- State: stages 123-140 each run 30,000 frames on the PC (4 players, `--mash 3`); 128 also with seeds 1, 7, 11; the
  normal game runs; `make compare` OK. Not tested on the Switch. The PS2 build is not patched.

## Step 112: choosing a DSi stage in the Switch start menu (2026-12-04)

- With `fsae.app` on the card, the start menu has `L/R: DSi stage: off / 123-140`. This replaces step 107's
  `dsi_level.txt`. The stage is loaded when the menu closes; as before it takes the place of every ordinary stage and
  the room before the first, so the game's own menus still come first.
- State: builds; the menu has not been seen on the Switch.

## Step 113: where the Realm of Memories looks come from (2026-12-04)

- Method: matched sizes of `zeldat.bin` entries to find three parallel sheet sets, found the table naming them in the
  ARM9 binary, then the code reading it and the byte choosing the row. Details in `DSi Levels and Resolution.md`.
- First melonDS run showed the normal Link everywhere: the test loads stages inside Talus Cave, whose area number is
  below 5. With that check removed in memory, stages 124 and 125 showed their looks.
- State: investigation only; the port still draws the GBA's Link.

## Step 114: Realm of Memories looks in the port (2026-12-04)

- Sheets: the DSi's `zeldat.bin` 147 equals the GBA's data at `gUnknown_0844DD74 + 0x4960` tile for tile, and the
  three frame tables are identical. `dsi_level.h` copies the themed sheets over the GBA's at load.
- Colours: the DSi swaps `zeldat.bin` palette entries by theme (remap table at 0x020CFA18) while loading sprite palette
  group 2 (entries 1, 2, 0). The port appends the themed entries to the stage's palette list.
- Theme by tileset: 7 and 9 NES, 8 Link's Awakening, others normal.
- Not done: the themed item and HUD graphics (remap table at 0x020CF904: entries 180, 184, 645). The sheets stay
  themed for the whole session once such a stage is chosen. Players 5-8's colours not checked.
- State: stages 123-140 and the normal game run on the PC; 124 and 125 looked at in screenshots; `make compare` OK.
  Not tested on the Switch.

## Step 115: the DSi edition's controls on Switch (2026-12-04)

- User's layout: A interact/lift, B sword, Y item, X whistle (not in the port), + pause, − map overlay, L/R swap
  Links (single player, not in the port).
- GBA side: R lifts (step 103); holding L opens the map overlay (PC host, `--inputs0` with L on DSi stage 123,
  screenshot); Select toggles a per-player flag that hides the arrows to other players (read from the code, not seen
  on screen). GBA A as "use item" is inferred, not tested.
- `tools/switch/nx.h` `keys()`/`pad_keys()`: the new layout applies in a stage only (`sShared`) and not while paused
  (`gUnknown_03000E20.unk11`, 0x03000E31, non-zero), so menus keep A = confirm. Select moved to a left stick click, the
  sound-mix toggle from X to a right stick click. Sideways Joy-Con: by position (right interact, bottom sword, left
  item), stick click = map.
- State: built; the mapping is Switch-only code and has not run on the console.

## Step 116: the DSi's streamed tracks (2026-12-04)

- The Anniversary Edition's eight `.wave` files are mono recordings (the user pointed at a rip of them; identical to
  the files in `fsae.app`). `knife_sound.bin` gives each one's loop start and end in samples, rate (16384 or 23802 Hz,
  not the rip headers' 16000/24000), volume and format (2: IMA ADPCM, low nibble first; 0: signed 8-bit).
- Which stage plays which: a 9-entry table of song numbers at ARM9 0x02103696 (491-497, minus 490 = stream), read at
  `0x2049a00`: stages 123-131 are tri_gnd, yum_fie, zelda_gnd, tri_cas, yum_dng, zelda_gnd, tri_gnd, yum_tal,
  zelda_und. The order matches each stage's look. `zelda_tit` is in none of them.
- In those stages the GBA's background song is 408 (logged); `dsi.h` plays the recording in its place, in the "DSi
  music" sound mode only, following 408's restarts, pause, stop and fade. The volume byte is applied linearly
  (assumed). Other songs and jingles stay sequenced.
- Checked on the PC host: all nine load and play (`--wav`), no clipping, level close to stage 135's sequenced music.
  Not listened to, and not compared with the DSi.
- Possible later change (user, 2026-12-04): replace the streamed recordings with sequenced versions matching each console (NES/Famicom, Game Boy, SNES/Super Famicom).

## Step 117: the Switch log over nxlink (2026-12-05)

- `nxlink -s` showed only "server active": stderr went to `log.txt` alone. A devoptab for stderr (`nx.h` `log_open`) now
  writes the file and, when started over nxlink, sends each line to the computer without waiting for the network.
- Built; not yet run on the console.

## Step 118: screen output on two cores (2026-12-05)

- Console log, 8 players at 1080p: 30.0 fps; drawing 8.6 ms, game 3.5 ms, screen output 27.2 ms (menus 15.9). The
  sound queue ran empty every frame, from the low frame rate.
- The presenter (core 1) now scales the top half of every screen and a helper on core 2 the bottom half (`scale()`
  takes a row range). The log shows the scaling time within screen output, to separate the display conversion.
- `scale_test.c` passes with each picture scaled in two halves. Built; speed not yet measured on the console.

## Step 119: our own display conversion, and queued log writes (2026-12-05)

- Console log after step 118: still 30 fps; screen output 18.5 ms, of which scaling 8.8 and the rest about 9.8, the same
  in menus: libnx's linear-to-block-linear conversion and cache flush on one core.
- No `framebufferMakeLinear` now: the port keeps its own linear picture and `scale.h` `blocklinear()` converts it, half
  on each screen core. `scale_test.c` checks every byte against the layout's address formula at 720p and 1080p (passes).
- The same log showed 80-93 ms longest frames (33 before), probably step 117's log writing straight to the card from the
  game's thread (not confirmed). Lines are now queued and written by a thread.
- Built; not yet run on the console.
- Console (user, 2026-12-05): 8 players now keep 60 fps. CPU use about 75% on core 1, 85% on cores 2 and 3, 40% on
  core 4 (as the user's monitor numbers them). Scaling on the GPU is put off until needed. No new log yet, so the
  stutter fix is not confirmed.
- User, 2026-12-05: the stutter seems gone (by eye; no log checked).

## Step 120: a faster Switch build (2026-12-05)

- `tools/switch/build.sh` retranslated the game (90 s) and recompiled every file for PC and Switch, two at a time: 7 min.
- Now: translation is skipped unless the port ROM, its symbols or the scripts change; `tools/switch/cc.sh` skips a
  compile unless the command, compiler or preprocessed source changed; 6 jobs (a large file peaks at 464 MB; `JOBS=`
  overrides). `PORT_SUM` goes to `boot.c` only.
- Measured: full build 3 min 35 s, nothing changed 7 s, one line in `nx.h` 8 s. The PC host still runs a stage.
- Delete the output directory's `code/` and `build/switch/` to force everything.

## Step 121: every player's keys after a stage, for the credits (2026-12-07)

- User, 3-player Switch session: in the credits (single-screen setup, as the original) player 1's keys moved every Link.
- Cause: outside the shared stage only instance 0 runs (`sGames` = 1) and `link_exchange` gives the other players
  player 1's words; `gs_hook_ps2_port_keys` (every player's own buttons into the game's key tables) ran only while `sShared`.
- Fix (`tools/switch/shared.h`): `sSplit`, set when a stage is first shared, makes the hook run outside the stage too.
  The credits read the same tables (`sub_08037750`, `sub_0803DD94`). The PS2 `src/ps2/shared.c` is not changed.
- State: PC host and Switch build compile; a 4-player stage run is unchanged. Not run through the credits or on the console.
  Side effect to watch: the lobby and results screens also use each player's own keys now.

## Step 122: other players' sound effects (2026-12-07)

- Cause: an entity's sound effects are queued (count 0x0201EF20, ids 0x0201EDD0) and played from its draw step
  (`sub_08003688`) only if it is on the camera's screen (`sub_08003704`). The one world draws with player 1's camera, and the
  first draw step empties the queue, so sounds out of player 1's view were dropped.
- First try, wrong: restore the queue before each view's draw step. The audio came out bit-identical: the sound engine's
  track state is partly per player (overlay), so a sound played in a view pass is lost when the swap back happens.
- Now (`tools/switch/shared.h`): `gba_seen` records the entity and ids of a queue and whether player 1 had it on screen; in the
  view passes `queue_sounds` marks the unheard ones the view has on screen; `play_late` (called after `overlay_swap(0, 0)`
  in `run()`) plays them with `sub_0800D1C0` in player 1's memory. Each sound is played once, as on the first screen with
  it. Other Links' sounds keep the game's own +200 variant (as the original, for a Link that isn't the local one).
- PC, 4 players, 30,000 frames: the stage runs as before; the audio differs from the old build from the stage on (the
  extra sounds). Not listened to; not run on the console. The PS2 port is not changed. Sounds still follow the game's
  camera culling: nothing out of every screen is heard; no panning (later, see the audio design note).

## Step 123: tile changes on the other players' screens (2026-12-07)

- User, 3-player Switch session: objects on the screens other than player 1's weren't updated immediately.
- Reading, not reproduced: the game keeps no update culling for entities (`DoObjectEntity` runs them all), but tile changes (a
  bush cut, chest, door, switch: `sub_080144F0`, `sub_0801478C`, asm writers) set the BG map's rebuild flag
  `gUnknown_02000028[gUnknown_03000204]` only in the memory of the pass that ran them. That byte is in the per-player
  overlay (0x02000000-0x0200002C), so the view passes never rebuilt the other players' BG maps for a change; it showed when
  their camera scrolled.
- Fix (`tools/switch/shared.h`, `rt.h`/`rt.c`): `GSTATE_TRACE` also reports the entry of `sub_08008ED8` (`gba_map_build`);
  in the world pass it records whether the flag is set (`sDirty`, cleared each frame), and each view pass sets its own flag
  before its own `sub_08008ED8`. The flag is also set by player 1's own scrolling (1,898 of 30,000 frames in the test), so
  the others rebuild their map then too; frame time unchanged (0.55 ms, 4 players).
- State: PC host, 4 players, 30,000 frames: runs, screens look as before. A tile change on another screen wasn't staged, so the
  fix isn't confirmed, and other causes of the symptom (sprite state of entities, objects spawned by the room lists) weren't
  looked at. PS2 port not changed. Switch build: the code must be recompiled after the `rt.h` change (`build.sh` does it).

## Step 124: DSi floor behaviours renumbered (2026-12-07)

- Bug (user, 3-player Switch session): DSi stages load but chests can't be opened.
- Found: stage 127's chests are metatile 0x46 (closed) and 0x47 (open) in the DSi tileset, as the GBA's; their types are 269
  and 270, and the object (6, 24) (`sub_08053610`) waits for type 270. What differs is the floor-behaviour value the game reads
  through `0x0814791C`: type 269 is 0x2A on the GBA and 0x2B in the DSi's table (`zeldat.bin` 638).
- Aligning the two tables by their collision bytes: behaviours 0-17 are equal, the DSi has a new one at 18, and every GBA value
  from 18 up is one higher in the DSi (18 -> 19 ... 104 -> 105). The game's code compares with the GBA's numbers.
- Fix (`tools/switch/dsi_level.h`, `lv_type_table`): entry 638 is renumbered to the GBA's behaviours as it is loaded; the 10
  tiles with the new behaviour 18 get none (what 18 does isn't known).
- State: PC, 4 players, 40,000 frames: stages 127 and 136 run. No chest was opened in the test (random input), so the fix
  isn't confirmed. Other hard-coded numbers in the GBA code (metatile types such as 270, metatile ids such as 0x107) may
  differ in the DSi too: the alignment shows many shifts in the type tables above type 270. Not run on the Switch.

## Step 125: DSi input recordings for the host (2026-12-07)

- User: record a replay in melonDS and replay it with the recomp; inputs only for now, state matching probably later.
- Upstream melonDS (1.1) has no movie recording or scripting. BizHawk 2.11.1 has a melonDS-based NDS core with a DSi mode,
  `.bk2` movies and Lua (read from its GitHub tree; not run here). A DSi movie is recorded there.
- `tools/dsi_inputs.py MOVIE.bk2 OUT.inputs [--stage-from N] [--offset N] [--first N]` writes the host's `--inputs0` format.
  Mapping as in step 115 (stage: A -> GBA R, B -> B, Y -> A, Select -> L, Start; menus: A -> A, B -> B, L/R as they are); X and
  the L/R Link swap are dropped. It also reads a plain "FRAME BUTTONS" text file.
- Checked with a hand-made `.bk2` and a text file (the mapping and the offset come out as intended). Not checked on a real
  BizHawk movie: the `LogKey` layout is read generically and printed to stderr, to compare with the movie.
- Known limit: no timing correction (DSi 59.83 Hz, its own loads and random numbers against the host's path into a stage), so a
  replay holds in step only near its anchor frame (`--offset`). State comparison would need DSi memory dumps per frame.

## Step 126: the DSi stage select, all areas unlocked (2026-12-11)

- The DSi's "CHOOSE A STAGE" screen is a world map (user confirmed). Path in melonDS: Begin, a file, Start, Single player,
  partner color. A fresh file shows Chambers of Insight, Sea of Trees, Talus Cave, Death Mountain.
- Game state at `0x0212C7A8` (the DSi's `gUnknown_03006C80`: [0] players, [1] area), profiles at +0x28 + 8i; byte +5 of a
  profile is the progress, 2 bits per area, as the GBA's. `0x02048EE4` is the DSi's `sub_080397F0`; the map's setup is near
  `0x02078980`, and flag tests on the profile's first word at `0x0206F270` and `0x02082274`.
- Unlock by writing melonDS's process memory at the partner color screen: first word = 0xFFFFFFFF, byte 5 = 0xFF, both
  players. All of Vaati's Palace, Hero's Trial and Realm of Memories (a Triforce in the middle) then appear. Progress alone
  gives only Vaati's Palace. Which flag bit unlocks which new area isn't worked out.

## Step 127: DSi runs through the game's stage picker (2026-12-11)

- DSi picker (ARM9 near `0x0204DE28`; read, not traced): Realm of Memories is area 5, Hero's Trial area 6, each with its own
  pool (`0x02103DD4`, `0x02103E1C`). The run starts at pool index 0, 1 or 2 and adds 3 for each later stage, so the three
  slots beside the map cursor are three choices of a three-stage run, not three stages (corrects an earlier reading).
  Realm: 123/126/129 (normal look), 124/127/130 (Link's Awakening), 125/128/131 (NES). Hero's Trial: 132-134 start.
  The boss table (`0x02103D48`) has entries for areas 0-3 only.
- GBA side: `gUnknown_03006C80.unk4` counts stages cleared; every third pick (`unk4 % 3 == 2`) is the boss.
- Port: `sub_080133D0` asks a host hook (`ps2_dsi_stage`) before `sub_080132B0`; the hook returns the run's stage
  `s + 3 * (unk4 % 3)` outside the special modes (`unk2`, e.g. the room before the first stage). `dsi_level.h` loads each
  stage once and can put the GBA's tables, type tables and Link sheets back.
- Options: host `--dsi-run STAGE:fsae.app` (123-125, 132-134); Switch text menu L/R now picks one of the six runs.
  `--dsi-level` still forces one stage.
- Checked on the PC: `make compare` OK; all three stages of a run load, are put back and reloaded; with a temporary edit that
  skipped the `unk2` test, 132 and 123 started and played through the picker. A run without the option is unaffected.
- Not checked: a real stage clear (second and third stage, end of run), the way in through a red warp, the Switch build on
  the console. The third stage takes the boss's place; how the DSi ends these runs isn't known.

## Step 128: the DSi areas on the stage select (2026-12-11)

- User: the stage select with the DSi art and the new stages, chosen from there like normal.
- DSi: after the map, the new areas have a "CHOOSE A DOOR" screen (seen in melonDS for the Realm of Memories); the door
  is which of the three runs is played.
- Art (`lv_map`, `dsi_level.h`), from the user's file over the GBA's at load: map tiles `zeldat` 447, third tilemap 453
  (Triforce and tower, unlocked look; 452-457 are the other looks), background palette 51, Sea of Trees' sprites 462,
  area names `zeldat_us_en` 8 and 9. The GBA's other menu sheets are the DSi's byte for byte (460, 461, 463).
  Without 462 the GBA's sprites painted terrain over the Triforce and the tower.
- Menu (`src/rom2a.c`, `src/fs_game.c` under `PLATFORM_SWITCH`): entries 5 and 6, Vaati's (4) stepped over while locked,
  cursor at (136,102) and (232,102), no medals beside it. Up/down picks the door; the host draws three boxes for it.
  `ps2_dsi_run` tells the host the choice; the picker hook then loads the run's stages, and puts the GBA's tables back
  for any other area. The Switch text menu's L/R choice is gone: the map is on whenever `fsae.app` is there.
- Test method: a temporary edit in `boot.c` setting the main state to 5 (stage select) in the replay run, with scripted
  keys. For Vaati's entry, byte `0x02016D6A` held at 1 while the screen set up.
- Checked on the PC: every entry with its name and cursor, Vaati's Palace forced on, Hero's Trial starting stage 132 from
  the map, Sea of Trees with and without the DSi file; `make compare` OK. A build trap:
  `make NONMATCHING=1 objects` leaves objects `portrom.py` can't relink, so run `make compare` again before `build.sh`.
- Not checked: the Switch, a Realm start from the map, a run's later stages and end.
- Limits: a DSi run counts as Sea of Trees (area 0) for its boss slot and progress, so clearing one would raise Sea of
  Trees' record; always unlocked; English names only; no door screen.

## Step 129: the DSi's door screen (2026-12-11)

- DSi (state machine around ARM9 `0x0202AF70`, struct `0x021349A0`): +2 the door (0 left, 1 middle, 2 right), +3 the number
  of open doors (1-3, from the byte at game state +0x90, two bits per new area). Left/Right move, A enters, B goes back. With
  one door the Links walk straight in; with two the choice is left or right. Door to run (`0x0202B4E4`): left the first
  (123, normal), middle the third (125, NES), right the second (124, Link's Awakening). Step 128 had the order 0, 1, 2.
- Graphics: gfx groups 41 (Realm) and 40 (Hero's Trial), palette groups 53 and 52: `zeldat` BG tiles 500/498, tilemaps
  491, 492, 501/499, palettes 68/67 and 66 (objects), doors 495 with 496/497 over it, `zeldat_us_en` 15 (banner), 16 (ring).
  Door sprites found by matching them against a melonDS screenshot: all at 1.0 (32 x 32, palettes 4 gold, 2, 3 silver).
- Port: the door screen is a state of the game's own menu (byte `0x02016D69`, `sub_080304FC`), so every instance follows
  player 1's keys; the host draws it over the map from pictures built at load (`lv_doors`, cut to 240x160: 8 columns off each side, the bottom 32 rows). A centred crop (16 rows
  off the top and bottom, banner kept at the top) was tried; the user prefers this one, and it may change (2026-12-11).
- Checked on the PC: open, move, back, enter, both areas, stages 124 and 133 from the right door; `make compare` OK.
- Missing against the DSi: the Links and their walk in, B/A buttons, the wings by the middle door, the DSi's arrows, the
  opening door; all three doors are always open. Not run on the Switch.

## Step 130: runs of three stages, no boss (2026-12-11)

- User: the DSi's new areas may have no boss. Confirmed in the ARM9 code: the advance function (`0x02049454`, the DSi's
  `sub_08039D64`) adds one to the stage count for areas 5 and 6 and ends the run at 3, without ever calling the boss flag
  (`0x020493E0`, `unk4 % 3 == 2 -> 129`, which the GBA applies to every area). The post-stage code (`0x0204884C`) then
  records the run (`0x02048CB8`: the area's door count is raised to the cleared door's number + 1, all three cleared sets a
  flag on every player) and goes to the result state.
- Port (`src/fs_game.c`): `ps2_dsi_run_on` (host hook) makes `sub_08039CD4` leave `unk5` at 0 and `sub_08039D64` return 1 when
  `unk4` reaches 3. Without this the third stage would have been played as a GBA boss stage (boss flag: no stage song, no
  opening objects).
- Checked on the PC with a temporary flag in ROM space that put the stage clear sequence on at chosen frames: door left,
  stages 123, 126, 129 loaded in turn, `unk4` 1, 2, 3, `unk5` 0 throughout, then the result states (4, 7) and the stage
  select again (5). The temporary code is removed. Stage clears were forced, not played.
- Not done: the DSi's door counts and clear flags (needs the save format; the user will provide a save); the GBA's result
  screens after a run haven't been looked at for the DSi stages.

## Step 131: themed item sheet for the Realm of Memories looks (2026-12-11)

- The DSi's graphics remap table (0x020CF904, looked up by 0x02029AB8 with the theme byte) names three entries: 180 (the
  8 KB item and object tile sheet), 184 and 645 (256-byte palette blocks). 184, 645 and their themed replacements are
  byte-identical to each other and to the GBA's palettes at 0x49D168, so only 180 needs work: themed 643 (NES) and 651
  (Link's Awakening). The GBA keeps that sheet raw at ROM 0x49AC28 with the same tile layout (compared side by side).
- `lv_theme_sheets` in `dsi_level.h` now swaps that sheet along with Link's three, and puts the GBA's back.
- Checked on the PC: `make compare` OK; stage 124 loads and the sheet in ROM differs from the GBA's. The first screens show
  no difference (hearts, rupees and keys appear only as drops), so it isn't seen on screen yet. Not tested on the Switch.

## Step 132: temporary tunic colours for players 5-8 (2026-12-12)

- Before: players 5-8's Links used sprite palettes 11-14, which hold other sprites' colours (pink, tan, brown).
- All 16 sprite palettes are in use, so the colours are applied at draw time. The vendored renderer
  (`software-obj.c`) has a hook, `mgbaObjPalette`, unset on the PS2. The host's `link_palette` (`boot.c`) takes
  16-colour sprites with palette 7 + f and tiles 32f..32f+31 (f = 4..7, more than 4 players) and returns Link 1's
  live palette with tunic entries 3-5 and pale entry 7 replaced: orange, white, teal, pink.
- Colours are temporary (user, 2026-12-12). Yellow was dropped: it blends into Link's hair and belt.
- shortcut: the tunic follows fades to black through Link 1's white, not fades to white. HUD badges and arrows for
  players 5-8 are unchanged.
- State: seen in an 8-player PC run (all four colours, each in its own view). Not tested on the Switch.

## Step 133: DSi music forced on in Realm of Memories stages (2026-12-12)

- Reported: stages chosen on the stage select played the wrong music. The Switch log showed `sound GBA` throughout: the
  recordings play only in "DSi music" mode, and the choice on the start menu goes back to GBA at every launch.
- `dsi_stage_stream` (`dsi.h`) now turns DSi music on when a stage 123-131 is loaded, and puts the previous choice back
  at the next other stage or at the stage select (user's choice, 2026-12-12).
- Checked on the PC with the sound choice off: stage 125 started its recording (song 408, `zelda_gnd`). Going back to
  the stage select wasn't reached. Not listened to, not tested on the Switch.

## Step 134: a crash in Realm stage 123 with 8 players, not found yet (2026-12-12)

- Atmosphere report 01797087919: a deliberate abort, `gstate_bad` from `sub_0805ED78` (type 6 object, two states at
  0x081414F0) under `DoObjectEntity`, about a minute into stage 123. Its state-1 handler `sub_0805EE88` indexes tables
  by the player's form; whether forms 4-7 matter here isn't known.
- The log had no message: log lines are queued for a thread and `svcBreak` cut it off. `die` now writes the queue first.
- Not reproduced on the PC: six 90,000-frame runs with `--dsi-level 123` and 8 players. A crash in a scripted run that
  jumped from a running stage to the stage select (a spawner with a list pointer into graphics data) is probably the
  script's doing: it didn't happen without the jump.

## Step 135: a log per session on the Switch (2026-12-12)

- `log.txt` was overwritten at every launch. Each session now writes `logs/YYYY-MM-DD_HH-MM-SS.txt` (console clock) in
  the app folder. Old logs are never removed.
- Built; not run on the Switch.

## Step 136: the bomb crash: a function without its entry point (2026-12-12)

- The new session log named it: `jump to 0805ee88 isn't an entry` (4 players, stage 123, a bomb from cut grass).
- `sub_0805EE88` (state 1 of a tile-watching object) uses agbcc's far jump (`bl` within the function). The literal
  pool after it decoded as instructions up to an invalid one, so the translator dropped the whole path from offset 0,
  while the call table still listed offset 0.
- `gstate2c.py` `flow` now ends a path quietly at bad data after a `bl` into the same function.
- 17 other functions still have no entry 0 (08000B04, 08001110, 08001CD8, 08002EB4, 08003E80, 0800505C, 08006544,
  08006732, 08006B12, 0800A550, 0800AA18, 0800AB54, 0800ABAA, 0800AD54, 0800AD86, 080B7C50, 0812CC58).
- State: built for the Switch and the PC; the bomb case itself not replayed. PS2 build not rebuilt.
- Looked at the 17 (same day): none is a Thumb function that is called at its start. Most are data labelled as
  functions; 08001CD8, 08002EB4 and 080B7C50 are called at +0x28, +4 and +0x1C, which are table entries; 0812CC58 is
  ARM code copied to IWRAM (and 08002EB4's start is a copy source). No change needed. The translator's 6 reported
  failures (`report.txt`) weren't looked at.

## Step 137: an 8-player run of Realm stage 123 on the Switch (2026-12-12)

- Finished with no crash; the run moved to stage 126 with its own recording. Whether a bomb case like Step 136's came up
  isn't known.
- Lag: 60 fps except some windows, worst 53.8 fps with 69 late frames, about 10 minutes in; audio gaps with them. Drawing
  9.9 ms and game 5.5 ms a frame there, against about 12 ms together when quiet.
- The user's report: the Links were at the north-northeast end of the stage, facing several enemies. Not reproduced or
  profiled.

## Step 138: two plans written down (2026-12-12)

- Added to the planning doc, neither started: Switch rendering performance (GPU scaling, then drawing views on the
  other cores), and recording on the Switch to replay on the PC.

## Step 139: item icons shared between players (2026-12-16)

- Reported from play on the Switch: HUD item icons not updating, sometimes in the wrong colour.
- Cause: the HUD (`sub_0802CFBC`) keeps the loaded item and the icon's palette number per player, but copies the icon's
  128 bytes to OBJ VRAM 0x06015D00, which wasn't in the per-player overlay. Every view drew the last upload, in its own
  colour, and no player's HUD loaded theirs again. The overlay map came from dumps where everyone held the shield.
- Fix: the range added to `overlay_ranges.py` and, by hand, to the generated `overlay_ranges.h` (shared with the PS2).
- Checked on the PC: items poked to 1-4 gave four swords before and sword, boomerang, bow, bomb after; 8 players with
  items 1-8 right (5 has no icon). Not tested on the Switch or the PS2.
