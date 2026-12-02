#!/bin/sh
# Build XZ Utils 5.8.4 for DOS (DJGPP): XZ.EXE, UNXZ.EXE and XZCAT.EXE (the
# same program; it goes by its name) for C:\BIN, third_party/xz/README.vmdos.
# make runs it (into deps/xz); nothing prebuilt is kept in git.
#   OUT=dir      where the .EXEs go (default deps/xz)
#   DJGPP=dir    a DJGPP cross toolchain (bin/i586-pc-msdosdjgpp-gcc); else one
#                on PATH, else tools/get-djgpp.sh fetches one into deps/djgpp
#   XZSRC=dir    a checkout of xz's git to take the source from (else cloned)
#   XZ_GIT=url   clone from here (default: the Tukaani project's GitHub; the
#                tag's commit is checked, so any mirror gives the same source)
# Needs git, make; upx if there. xz has its own DJGPP build (dos/Makefile),
# used as it is but for file times: third_party/xz/dos.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
port=$root/third_party/xz
out=${OUT:-$root/deps/xz}
tag=v5.8.4
rev=d3e650e63c110e830fd5391e7f8b45df0b91d3da   # "Bump version and soname for 5.8.4"
p=i586-pc-msdosdjgpp-
if [ -n "$DJGPP" ]; then PATH="$DJGPP/bin:$PATH"
elif ! command -v ${p}gcc > /dev/null; then
    sh "$root/tools/get-djgpp.sh" "$root/deps/djgpp"
    PATH="$root/deps/djgpp/bin:$PATH"
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/build-xz.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

fail() {
    mkdir -p "$root/deps"
    cp "$1" "$root/deps/xz-build.log"
    grep -E ': (fatal )?error:|\*\*\*|: command not found|: No such file|cannot execute|undefined reference' "$1" | head -20
    echo "--- last lines of $root/deps/xz-build.log:"
    tail -15 "$1"
    exit 1
}

S=$tmp/xz
if [ -n "$XZSRC" ]; then
    git -C "$XZSRC" archive --prefix=xz/ $rev | tar -x -C "$tmp"
else
    for url in ${XZ_GIT:-https://github.com/tukaani-project/xz https://git.tukaani.org/xz.git}; do
        rm -rf "$S"
        git -c advice.detachedHead=false clone -q --depth 1 --branch $tag "$url" "$S" 2>/dev/null &&
            [ "$(git -C "$S" rev-parse HEAD)" = $rev ] && break
        echo "build-xz: no $tag ($rev) from $url, trying the next" >&2
        rm -rf "$S"
    done
    [ -d "$S" ] || { echo "build-xz: couldn't get xz's source" >&2; exit 1; }
fi

# xz's dos/Makefile, cross: its getopt.h is lib/getopt.in.h as it is (the
# Makefile would copy it with DJGPP's update), and xz.exe is linked here, as
# a plain DJGPP program (its rule puts CWSDPMI's stub on it with DOS's copy:
# vmdos has DPMI), with dos/xz-dos.c for the file times. A 486 runs it.
cp "$S/lib/getopt.in.h" "$S/dos/getopt.h"
${p}gcc -O2 -march=i486 -Wall -c "$port/dos/xz-dos.c" -o "$tmp/xz-dos.o"
printf 'vmdos-xz: $(OBJS)\n\t$(CC) $(ALL_CFLAGS) $(OBJS) $(LDFLAGS) -o xz.exe\n' > "$tmp/vmdos.mk"
make -C "$S/dos" -f Makefile -f "$tmp/vmdos.mk" -j"$(nproc 2>/dev/null || echo 2)" CC=${p}gcc \
    CFLAGS="-O2 -march=i486 -mtune=pentium -Wall" \
    CPPFLAGS="-DHAVE_FUTIMES -include $port/dos/xz-dos.h" LDFLAGS="$tmp/xz-dos.o" vmdos-xz \
    > "$tmp/build.log" 2>&1 || fail "$tmp/build.log"
${p}strip "$S/dos/xz.exe"

rm -rf "$out"
mkdir -p "$out"
if command -v upx > /dev/null; then
    upx -q --best -o "$out/XZ.EXE" "$S/dos/xz.exe" > /dev/null
else
    cp "$S/dos/xz.exe" "$out/XZ.EXE"
fi
cp "$out/XZ.EXE" "$out/UNXZ.EXE"
cp "$out/XZ.EXE" "$out/XZCAT.EXE"
echo "build-xz: $out: XZ.EXE, UNXZ.EXE, XZCAT.EXE ($(wc -c < "$out/XZ.EXE") bytes each)"
