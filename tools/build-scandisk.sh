#!/bin/sh
# Build SCANDISK and DEFRAG (dos/scandisk) with DJGPP: dos/bin/SCANDISK.EXE and
# DEFRAG.EXE, which are committed, so the normal build doesn't need this.
#   tools/build-scandisk.sh          DJGPP on PATH, DJGPP=dir, or fetched into deps/djgpp
#   tools/build-scandisk.sh host     ./scandisk and ./defrag for Linux: images only (esp.img), text
set -e
cd "$(dirname "$0")/.."
f=third_party/fsck/src
opt="-std=gnu11 -O2 -Wall -Wextra -Wno-sign-compare -Wno-format-truncation -Wno-unused-function -I$f/compat -I$f"
if [ "$1" = host ]; then
    for p in scandisk defrag; do ${CC:-gcc} $opt $HOSTFLAGS -o $p dos/scandisk/$p.c $f/devio.c; done
    echo "scandisk, defrag (Linux): $PWD"
    exit
fi
command -v i586-pc-msdosdjgpp-gcc >/dev/null 2>&1 || {
    [ -n "$DJGPP" ] || { sh tools/get-djgpp.sh; DJGPP=$PWD/deps/djgpp; }
    PATH="$DJGPP/bin:$PATH"
}
for p in scandisk defrag; do
    P=$(echo $p | tr a-z A-Z)
    i586-pc-msdosdjgpp-gcc $opt -I$f/compat-dos -include $f/compat-dos/bsdtypes.h -s -o /tmp/$p.$$ dos/scandisk/$p.c $f/devio.c
    mv /tmp/$p.$$.exe dos/bin/$P.EXE 2>/dev/null || mv /tmp/$p.$$ dos/bin/$P.EXE
    rm -f /tmp/$p.$$ /tmp/$p.$$.exe
    echo dos/bin/$P.EXE
done
