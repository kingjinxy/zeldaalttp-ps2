# Anniversary Edition (DSi) levels and resolution: notes for the PS2 port

Notes from comparing the DSi *Four Swords Anniversary Edition* (DSiWare, KQ9E) with the GBA game (2026-11-23).
The DSi ROM and anything extracted from it stay in `reference/dsi/` and are never committed. Tools:
`tools/fs_rooms.py` (GBA stages and sub-rooms) and `tools/dsi_zelmap.py` (the DSi map file). How these were
found is in `Running Walkthrough.md`, Step 23.

## Level format (GBA)

- **Stage:** a descriptor from one of 6 pools (`gUnknown_0842B8A8`, 146 stages):
  - `[0]` map index;
  - `[1]` tileset (6 tilesets);
  - `[2]` slot count, `[4 + 2i]` slot positions;
  - `[12..19]` the four players' start points;
  - `+20` the object-layer table.
- **Maps:** every stage map is 63×63 metatiles (1008×1008 px), in two layers.
- **Sub-rooms:** each slot gets a random sub-room from the room pool with the stage's own number (216 sub-rooms
  in 4 pools). The pick must match the stage's variant (pool flags bits 30-31).
- **Map data:** loaded by `sub_0801484C` from MapDataDefinition records (Minish Cap format) relative to
  `gUnknown_0854F7E8`.

## DSi level data

- **Same formats, new containers.** The DSi game keeps the GBA formats throughout: stage descriptors,
  map-data records, the metatile layout, palette groups. The only change is that records name entries of its
  archive files instead of ROM offsets.
  - `zelmap.bin` holds maps, tile graphics and metatiles.
  - `zeldat.bin` holds palettes.
- **Tables** (addresses in the ARM9 binary):

  | Table | Address |
  |---|---|
  | Tileset table | 0x020D70F0 |
  | Stage map table | 0x020D7660 |
  | Palette groups | 0x021039B8 |
  | New-stage pool | 0x02103DD4 |

- **Existing maps are mostly unchanged.**
  - Stage maps: 71 of the 111 the stages use are identical. 40 have small design edits, mostly in the
    middle of the maps rather than at the borders, such as a reshaped water channel or lake shore. Stage
    map 94 is the exception, reworked with over 2,000 changed metatiles; not yet examined.
  - Sub-room layers: 379 identical, 55 small edits.
  - The map size is unchanged: still 63×63 metatiles.
- **New levels:** 18 new stages (map indices 123-140) using new tilesets 6-14:
  - 11, 13 and 14 are recolours of GBA tilesets 1, 3 and 0;
  - 12 pairs new graphics with tileset 2's metatiles;
  - 6-10 are new.

  `tools/dsi_zelmap.py --png DIR` renders all 18.

## What the new stages need (surveyed 2026-12-04)

- **No sub-rooms:** all 18 have 0 slots. **No per-room code:** layer table entries 6 and 7 are empty.
- **The layer table is longer than 8 words:** objects take further lists from it by index. The survey below read only
  lists 0 and 1.
- **Running in the port** (`tools/switch/dsi_level.h`, walkthrough Step 108): 127, 130, 135, 136, 138.
- **Objects:** 45 of their 52 (type, subtype) kinds also appear in GBA room lists. New to the lists: (3,0), (3,7),
  (3,25), (6,111), (6,112), (6,113), (6,115). Type 6 above 107 is past the GBA's handler table, so it's new code.
- **No new kinds at all:** stages 127, 136 and 138.

## Plan to get them playing

1. **Load one stage** (127) in the PC host, then the Switch: read the user's own `fsae.app` at run time; give the
   descriptor, layer table and object lists an address range the game can read (relocating their DSi pointers); have
   the map loader (`sub_0801484C`) take DSi records (zelmap entries, DSi BG character addresses, zeldat palettes).
   Forced by a test option, no menu.
2. **Check the shared kinds** on 127, 136 and 138: parameters, enemies, switches, exits.
3. **Tileset animations** (DSi table 0x020D712C).
4. **The new kinds:** find their DSi ARM9 handlers, work out what each does, write our own C. Check the three type 3
   kinds against the GBA handlers first.
5. **Progression:** how the DSi chooses and orders these stages, its menu entry, bosses, music, completion and save
   data. Not yet read from the DSi code.

## Resolution

- **What the DSi changed.** Only the camera centring: 128/96, half of 256×192, where the GBA uses 120/80.
  This is in the DSi area setup at 0x02056F80, the DSi version of `sub_08015DD8`. The camera is still clamped
  to the same 1008-pixel map size, and no maps were changed for the bigger screen.
- **320×240 on the PS2 can't show past a map's edges.** The camera clamps to the map, and 320×240 is far
  smaller than 1008×1008.
- **It does show more around each play area.** A map is a canvas: play areas surrounded by filler (rock, brick
  or sky), and sometimes separate areas side by side.
  - Compared with the GBA, 320×240 shows 40 px more on every side. The DSi shows 8 px more on the left and
    right and 16 px more on the top and bottom.
  - The filler is drawn tiles, so nothing looks broken.
  - Near the edges, players may see neighbouring rooms or hidden areas that the GBA screen kept off-view.
    It's a design side effect, which the DSi already accepts in a milder form.
- **Port work the wider view needs:**
  - **Map drawing:** the GBA streams the map into a 256×256 wrapping hardware tilemap, which can't hold a
    320-px view. The PS2 renderer should draw straight from the full 64×64-metatile map in the layer buffers
    (0x0201F020 top, 0x0200B320 bottom).
  - **Object ranges:** the ranges that decide which enemies and objects update and draw are probably tied to
    the 240×160 screen. If so, a wider view shows enemies frozen or appearing late near the edges. The DSi must
    have widened these, so its code shows where.
- **Not yet checked:** boss rooms, transitions, and any mode that sets a smaller camera area than the full
  map. These are the places a wider view is most likely to show something unintended.

## The new object kinds, as seen (2026-12-04)

- (3,0), (3,7), (3,25): drawn correctly by the GBA code (the user confirmed the looks); behaviour not compared.
- (6,115): a moving platform over a pit (stages 129 and 133), watched in the DSi game under melonDS.
- (6,111), (6,112), (6,113): their records name further lists by index and the lists hold object records, so probably
  controllers with no graphic that spawn or remove groups of objects. Inference, not checked.

Method for watching the DSi game: melonDS 1.1 with its ARM9 GDB stub; at stage select, point the stage pool entries
(pointer table 0x02103D84, counts 28, 29, 27, 30; the opening room's entry 0x02103EAC) at a new stage's descriptor and
move its start points. Discard melonDS's output: the stub can repeat a message without end and fill the disk. Save
states left it stuck.

## Realm of Memories: Link's look

- **Graphics sets** (table at 0x021184E0, four `zeldat.bin` entries per row): normal {147, 148, 149, 165}, NES
  {640, 641, 642, 165}, Link's Awakening {648, 649, 650, 165}. Entries 147-149, 640-642 and 648-650 have the same
  sizes (101920, 77664, 67680 bytes), and the frame tables (0x0211851C) don't depend on the theme.
- **Theme:** byte 0x0212C836, set at 0x020498E0 from the stage's tileset, and only when the area number (byte
  0x0212C7A9) is 5 or more. The row offset is `byte[0x02118510 + theme]` = 0, 0x10, 0x20, 0, 0x10.

  | Stages | Tilesets | Look |
  |---|---|---|
  | 124, 127, 130 | 8 | Link's Awakening |
  | 125, 128, 131 | 9, 7 | NES |
  | 123, 126, 129 | 6, 10 | normal |

- **Seen in melonDS** (check at 0x020498F4 removed): 124 and 125 show their looks, 123 the normal one.
- **In the port** (walkthrough Step 114): sheets and sprite palettes. Palette remap table 0x020CFA18, graphics remap
  table 0x020CF904 (the item sheet ported in Step 131; the other two entries are palettes, same in every theme).
