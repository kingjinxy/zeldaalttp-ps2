#!/bin/bash
# Switch experiment: builds OUTDIR/boot (tools/switch/boot.c) from the translated code check.sh left in OUTDIR.
#   tools/switch/check.sh OUTDIR && tools/switch/boot.sh OUTDIR
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); O=$(realpath "$1"); M=$R/src/ps2/mgba
addr() { arm-none-eabi-nm "$R/zeldaalttp.elf" | awk -v n="$1" '$3==n{print "0x"$1; exit}'; }
{
    for f in rom2_read_keys sub_0800C54C sub_08036864 sub_080368A0 sub_0800D788 sub_0802C940 sub_0800B524 sub_08015D9C \
             sub_08008ED8 sub_0802CD3C sub_08000BAC sub_08037574 sub_0802D988 sub_08037554 sub_0803781C DoObjectEntity \
             sub_08052A88 CreateObject sub_08012824 sub_08003688 sub_08003704 sub_0800D1C0; do
        echo "#define F_$f $(addr $f)"
    done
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
"$R/tools/switch/cc.sh" "$O/boot.o.d/boot.o" "$R/tools/switch/boot.c" gcc $F -Wall -Wno-unused-function -fno-strict-aliasing -I"$R/include" -I"$R/tools/switch" -I"$O"
for f in "$M"/src/gba/renderers/*.c "$R/src/ps2/mgba_stubs.c"; do "$R/tools/switch/cc.sh" "$O/boot.o.d/$(basename "$f" .c).o" "$f" gcc $F -w; done
gcc -o "$O/boot" "$O/boot.o.d"/*.o "$O"/code*.o "$O/table.o" -lm
