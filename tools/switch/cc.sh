#!/bin/sh
# Compile unless nothing changed:   cc.sh OBJECT SOURCE COMPILER FLAGS...
# The key is the command, the compiler's version and the preprocessed source (so a changed header counts).
set -e
obj=$1 src=$2; shift 2
pre=$obj.i
"$@" -E "$src" -o "$pre"
key=$({ echo "$*"; "$1" --version; cat "$pre"; } | sha256sum)
rm -f "$pre"
[ -f "$obj" ] && [ "$(cat "$obj.key" 2>/dev/null)" = "$key" ] && exit 0
rm -f "$obj.key"
echo "compiling ${src##*/}"
"$@" -c "$src" -o "$obj"
echo "$key" > "$obj.key"
