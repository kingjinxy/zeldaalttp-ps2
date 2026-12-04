#!/bin/bash
# The Switch build: OUTDIR/fourswords.nro from the translated port ROM in SWDIR (rom2c.py OUT PORTDIR, after boot.sh
# SWDIR has written handlers.h). Needs devkitPro's switch-dev. The .nro holds code translated from the user's ROM:
# never commit or share it.   tools/switch/nro.sh SWDIR OUTDIR
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); S=$(realpath "$1"); mkdir -p "$2"; O=$(realpath "$2"); M=$R/src/ps2/mgba
export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}; DKP=$DEVKITPRO; CC=$DKP/devkitA64/bin/aarch64-none-elf-gcc
ARCH="-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE"
F="$ARCH -O2 -ffunction-sections -D__SWITCH__ -I$DKP/libnx/include -I$R/include -I$R/tools/switch -I$S"
# the ROM image this code was translated from (SWDIR/../port/port.gba, as build.sh lays them out): checked at start
P="$S/../port/port.gba"
F="$F -DPORT_SUM=$(python3 -c "import struct,sys; d=open(sys.argv[1],'rb').read(); print(sum(struct.unpack('<%dI' % (len(d)//4), d)) & 0xFFFFFFFF)" "$P")u"
F="$F $EXTRA"  # e.g. EXTRA=-DAPPLET_DIAG
G="-I$M/include -I$M/src -include mgba/flags.h -DNDEBUG"
$CC $F $G -Wall -Wno-unused-function -fno-strict-aliasing -c "$R/tools/switch/boot.c" -o "$O/boot.o"
for f in "$M"/src/gba/renderers/*.c "$R/src/ps2/mgba_stubs.c"; do $CC $F $G -w -c "$f" -o "$O/$(basename "$f" .c).o"; done
ls "$S"/code*.c "$S/table.c" | xargs -P2 -I{} sh -c '$0 $1 -w -fno-strict-aliasing -c "$2" -o "$3/$(basename "$2" .c).o"' "$CC" "$F" {} "$O"
$CC -specs="$DKP/libnx/switch.specs" $ARCH "$O"/*.o -L"$DKP/libnx/lib" -lnx -lm -o "$O/fourswords.elf"
"$DKP/tools/bin/nacptool" --create "Four Swords port (experiment)" "local build" "0.1" "$O/fourswords.nacp"
"$DKP/tools/bin/elf2nro" "$O/fourswords.elf" "$O/fourswords.nro" --nacp="$O/fourswords.nacp"
cp "$P" "$O/port.gba"
ls -l "$O/fourswords.nro" "$O/port.gba"
