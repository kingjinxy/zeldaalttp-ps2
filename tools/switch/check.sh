#!/bin/bash
# Switch experiment: translate the whole ROM, build it as a 64-bit program with tools/tr_check.c, and write the list of
# functions to trace.   tools/switch/check.sh OUTDIR [TRACE.gz...]
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); O=$(realpath -m "$1"); shift
if [ ! -x "$O/check" ]; then
    python3 "$R/tools/switch/rom2c.py" "$O" 2> "$O.rom2c.log"
    # tr_check.c includes "tr_check.h" for its types and macros; its abort function is static, so name it for rt.c
    printf '#include "gba_tr.h"\ntypedef void (*tr_fn)(void);\ntr_fn tr_lookup(u32);\nconst char *tr_name(u32);\nu32 tr_missing(const char *);\nvoid *tr_ptr(u32 a, int write);\nvoid tr_write(u32 a, u32 v, int size);\n' > "$O/tr_check.h"
    { sed 's/^static void tr_abort(/void tr_bad(/; s/\btr_abort(/tr_bad(/g' "$R/tools/tr_check.c"; } > "$O/harness.c"
    gcc -O1 -w -c "$O/harness.c" -o "$O/harness.o" -I"$O" -I"$R/include" '-DRD8(a)=(*(u8*)tr_ptr((a),0))' \
        '-DRD16(a)=(*(u16*)tr_ptr((a),0))' '-DRD32(a)=(*(u32*)tr_ptr((a),0))'
    ls "$O"/code*.c "$O/table.c" "$R/tools/switch/rt.c" | xargs -P4 -I{} sh -c \
        'gcc -O1 -w -fno-strict-aliasing -I"$1/include" -I"$1/tools/switch" -I"$2" -c "$3" -o "$2/$(basename "$3" .c).o"' _ "$R" "$O" {}
    gcc -o "$O/check" "$O"/*.o -lz
fi
[ $# -eq 0 ] || "$O/check" "$R/baserom.gba" "$@"
