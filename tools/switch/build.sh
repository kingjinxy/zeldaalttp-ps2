#!/bin/bash
# Everything from a `make compare` tree: the port's ROM image (OUT/port), its translation (OUT/code), the PC host
# (OUT/code/boot) and, with devkitPro installed, the Switch program (build/switch/fourswords.nro).
#   tools/switch/build.sh OUT
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); mkdir -p "$1"; O=$(realpath "$1")
python3 "$R/tools/switch/portrom.py" "$O/port"
# translate (90 s) only when the port ROM, its symbols or the scripts changed
key=$({ cat "$O/port/port.gba" "$O/port/overrides.txt" "$O/port/veneers.txt" "$R"/tools/switch/rom2c.py "$R"/tools/*.py
        arm-none-eabi-readelf -sW "$O/port/moved.elf"; } | sha256sum)
if [ "$(cat "$O/code/.key" 2>/dev/null)" != "$key" ]; then
    rm -f "$O/code/.key"
    python3 "$R/tools/switch/rom2c.py" "$O/code" "$O/port" 2> "$O/rom2c.log"
    echo "$key" > "$O/code/.key"
fi
# JOBS: a large file takes about 0.5 GB to compile
ls "$O"/code/code*.c "$O/code/table.c" | xargs -P"${JOBS:-6}" -I{} sh -c \
    '"$1/tools/switch/cc.sh" "$2/$(basename "$3" .c).o" "$3" gcc -O1 -w -fno-strict-aliasing -I"$1/include" -I"$1/tools/switch" -I"$2"' _ "$R" "$O/code" {}
"$R/tools/switch/boot.sh" "$O/code"
[ ! -x "${DEVKITPRO:-/opt/devkitpro}/devkitA64/bin/aarch64-none-elf-gcc" ] || "$R/tools/switch/nro.sh" "$O/code" "$R/build/switch"
