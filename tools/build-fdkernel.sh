#!/bin/sh
# Rebuild third_party/fdkernel/KERNEL.SYS: the FreeDOS kernel, unmodified, with
# WIN31SUPPORT (Windows 3.1's 386 Enhanced mode needs it; release kernels leave it out).
# Needs git, nasm, upx and Open Watcom (WATCOM=/path, else .watcom/: make watcom).
set -e
top=$(cd "$(dirname "$0")/.." && pwd)
commit=5ffb550                          # tag ke2046
WATCOM=${WATCOM:-$top/.watcom}
[ -x "$WATCOM/binl64/wcc" ] || { echo "No Open Watcom in $WATCOM: make watcom" >&2; exit 1; }
export WATCOM PATH="$WATCOM/binl64:$PATH" INCLUDE="$WATCOM/h"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
git clone -q https://github.com/FDOS/kernel "$tmp/kernel"
cd "$tmp/kernel"
git checkout -q "$commit"
git submodule -q update --init country
ALLCFLAGS=-DWIN31SUPPORT NASMFLAGS=-DWIN31SUPPORT make all XCPU=386 XFAT=32 > build.log 2>&1 || { tail -20 build.log; exit 1; }
cp bin/kernel.sys "$top/third_party/fdkernel/KERNEL.SYS"
echo "third_party/fdkernel/KERNEL.SYS: FreeDOS $commit with WIN31SUPPORT"
