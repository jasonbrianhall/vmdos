#!/bin/sh
# Windows for Workgroups 3.11 on FreeDOS: builds the folder for C:\WFW (dos/wfw/
# and, from their sources, the FreeDOS kernel with its Windows support and
# FreeDOS's SHARE) and zips it. The release workflow attaches it to releases.
#   tools/build-wfw.sh [out.zip]          default: build/wfw311-freedos.zip
# Needs git, make, gcc, nasm, upx, zip and Open Watcom (WATCOM=/path, else .watcom/,
# fetched if it isn't there).
set -e
top=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$top/build/wfw311-freedos.zip}
case $out in /*) ;; *) out=$PWD/$out ;; esac
kernel=4102efc592f2730f19e80cac304f14340721f6db   # github.com/FDOS/kernel; SHARE is its submodule
WATCOM=${WATCOM:-$top/.watcom}
[ -x "$WATCOM/binl64/wcc" ] || sh "$top/tools/fetch-watcom.sh" "$WATCOM"
export WATCOM PATH="$WATCOM/binl64:$PATH" INCLUDE="$WATCOM/h"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
run() { "$@" > "$tmp/log" 2>&1 || { tail -40 "$tmp/log"; echo "failed: $*" >&2; exit 1; }; }

git clone -q https://github.com/FDOS/kernel "$tmp/k"
cd "$tmp/k"
git checkout -q "$kernel"
git submodule -q update --init --recursive
git apply "$top/dos/wfw/kernel.patch"
run make kernel COMPILER=watcom XCPU=386 XFAT=32 win=1
sed -i '/^file /s/\([a-z]\)\(,\|$\)/\1.obj\2/g' share/src/share.lnk      # wlink on Linux takes .o for granted
run make -C share/src COMPILER=ow "UPXARGS=upx --8086 --best"

w=$tmp/z/WFW
mkdir -p "$w/SRC" "$(dirname "$out")"
cp bin/kernel.sys "$w/KERNEL.SYS"
cp share/src/share.com "$w/SHARE.COM"
cp COPYING "$w/SRC/COPYING"
(cd "$tmp" && run wcl -ms -q -fe="$w/WFWPREP.EXE" "$top/dos/wfw/wfwprep.c")
for f in WFW.BAT INSTALL.BAT README.TXT; do sed 's/$/\r/' "$top/dos/wfw/$f" > "$w/$f"; done
cp "$top/dos/wfw/wfwprep.c" "$w/SRC/WFWPREP.C"
cp "$top/dos/wfw/kernel.patch" "$w/SRC/KERNEL.PAT"
printf 'FDOS/kernel %s\r\nFDOS/share  %s\r\n' "$kernel" "$(git -C share rev-parse HEAD)" > "$w/SRC/COMMITS.TXT"
# what Windows asks for is in there, and SHARE is a whole program
grep -aq 'build 2046' "$w/KERNEL.SYS" || { echo 'not the kernel expected' >&2; exit 1; }
[ "$(wc -c < "$w/SHARE.COM")" -gt 4000 ] || { echo 'SHARE.COM is too small' >&2; exit 1; }
rm -f "$out"
(cd "$tmp/z" && zip -9 -q -X -r "$out" WFW)
echo "$out: copy its WFW folder to C:\\"
