#!/bin/bash
# Everything from a `make compare` tree: the port's ROM image (OUT/port), its translation (OUT/code), the PC host
# (OUT/code/boot) and, with devkitPro installed, the Switch program (build/switch/fourswords.nro).
#   tools/switch/build.sh OUT
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); mkdir -p "$1"; O=$(realpath "$1")
python3 "$R/tools/switch/portrom.py" "$O/port"
python3 "$R/tools/switch/rom2c.py" "$O/code" "$O/port" 2> "$O/rom2c.log"
ls "$O"/code/code*.c "$O/code/table.c" | xargs -P2 -I{} sh -c \
    'gcc -O1 -w -fno-strict-aliasing -I"$1/include" -I"$1/tools/switch" -I"$2" -c "$3" -o "$2/$(basename "$3" .c).o"' _ "$R" "$O/code" {}
"$R/tools/switch/boot.sh" "$O/code"
[ ! -x "${DEVKITPRO:-/opt/devkitpro}/devkitA64/bin/aarch64-none-elf-gcc" ] || "$R/tools/switch/nro.sh" "$O/code" "$R/build/switch"
