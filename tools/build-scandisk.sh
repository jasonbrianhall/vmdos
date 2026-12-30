#!/bin/sh
# Build SCANDISK (dos/scandisk) with DJGPP: dos/bin/SCANDISK.EXE, which is
# committed, so the normal build doesn't need this.
#   tools/build-scandisk.sh          SCANDISK.EXE (DJGPP on PATH, DJGPP=dir, or fetched into deps/djgpp)
#   tools/build-scandisk.sh host     ./scandisk for Linux: images only (esp.img), text
set -e
cd "$(dirname "$0")/.."
f=third_party/fsck/src
src="dos/scandisk/scandisk.c $f/devio.c"
opt="-std=gnu11 -O2 -Wall -Wextra -Wno-sign-compare -Wno-format-truncation -I$f/compat -I$f"
if [ "$1" = host ]; then
    ${CC:-gcc} $opt $HOSTFLAGS -o scandisk $src
    echo "scandisk (Linux): $PWD/scandisk"
    exit
fi
command -v i586-pc-msdosdjgpp-gcc >/dev/null 2>&1 || {
    [ -n "$DJGPP" ] || { sh tools/get-djgpp.sh; DJGPP=$PWD/deps/djgpp; }
    PATH="$DJGPP/bin:$PATH"
}
i586-pc-msdosdjgpp-gcc $opt -I$f/compat-dos -include $f/compat-dos/bsdtypes.h -s -o dos/bin/SCANDISK.EXE $src
echo dos/bin/SCANDISK.EXE
