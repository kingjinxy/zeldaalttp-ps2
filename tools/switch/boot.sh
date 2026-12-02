#!/bin/bash
# Switch experiment: builds OUTDIR/boot (tools/switch/boot.c) from the translated code check.sh left in OUTDIR.
#   tools/switch/check.sh OUTDIR && tools/switch/boot.sh OUTDIR
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); O=$(realpath "$1"); M=$R/src/ps2/mgba
addr() { arm-none-eabi-nm "$R/zeldaalttp.elf" | awk -v n="$1" '$3==n{print "0x"$1; exit}'; }
{
    echo "static void set_handlers(void)"
    echo "{"
    for h in 1:DoPlayerEntity 3:sub_08009554 4:sub_08009F1C 6:DoObjectEntity 7:DoPlayerItemEntity 8:DoManagerEntity; do
        echo "    sHandlers[${h%:*}] = $(addr ${h#*:});"
    done
    echo "    sDelete = $(addr DeleteThisEntity), sAfterList1 = $(addr sub_0803E114), sAfterAll = $(addr sub_080126CC);"
    echo "}"
} > "$O/handlers.h"
mkdir -p "$O/boot.o.d"
F="-O2 -I$M/include -I$M/src -include mgba/flags.h -DNDEBUG"
gcc $F -Wall -Wno-unused-function -fno-strict-aliasing -I"$R/include" -I"$R/tools/switch" -I"$O" -c "$R/tools/switch/boot.c" -o "$O/boot.o.d/boot.o"
for f in "$M"/src/gba/renderers/*.c "$R/src/ps2/mgba_stubs.c"; do gcc $F -w -c "$f" -o "$O/boot.o.d/$(basename "$f" .c).o"; done
gcc -o "$O/boot" "$O/boot.o.d"/*.o "$O"/code*.o "$O/table.o" -lm
