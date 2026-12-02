#!/bin/sh
# Build GNU gzip 1.15 for DOS (DJGPP): GZIP.EXE, GUNZIP.EXE and ZCAT.EXE (the
# same program; it goes by its name) for C:\BIN, third_party/gzip/README.vmdos.
# make runs it (into deps/gzip); nothing prebuilt is kept in git.
#   OUT=dir        where the .EXEs go (default deps/gzip)
#   DJGPP=dir      a DJGPP cross toolchain (bin/i586-pc-msdosdjgpp-gcc); else one
#                  on PATH, else tools/get-djgpp.sh fetches one into deps/djgpp
#   GZIPSRC=dir    a checkout of gzip's git to take the source from (else cloned)
#   GZIP_GIT=url   clone from here (default: GNU's savannah, then a GitHub mirror;
#                  the tag's commit is checked, so any mirror gives the same source)
# Needs git, make; upx if there. No configure and no gnulib: gzip's own
# sources with third_party/gzip/dos (config.h and the few gnulib calls).
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
port=$root/third_party/gzip
out=${OUT:-$root/deps/gzip}
ver=1.15
tag=v$ver
rev=e6263160768c73f6117f3c1de78291a60f2cb796   # "version 1.15"
p=i586-pc-msdosdjgpp-
if [ -n "$DJGPP" ]; then PATH="$DJGPP/bin:$PATH"
elif ! command -v ${p}gcc > /dev/null; then
    sh "$root/tools/get-djgpp.sh" "$root/deps/djgpp"
    PATH="$root/deps/djgpp/bin:$PATH"
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/build-gzip.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# A failure: what failed and the end of the log; the whole log stays in
# deps/gzip-build.log.
fail() {
    mkdir -p "$root/deps"
    cp "$1" "$root/deps/gzip-build.log"
    grep -E ': (fatal )?error:|\*\*\*|: command not found|: No such file|cannot execute|undefined reference' "$1" | head -20
    echo "--- last lines of $root/deps/gzip-build.log:"
    tail -15 "$1"
    exit 1
}

S=$tmp/gzip
if [ -n "$GZIPSRC" ]; then
    git -C "$GZIPSRC" archive --prefix=gzip/ $rev | tar -x -C "$tmp"
else
    for url in ${GZIP_GIT:-https://git.savannah.gnu.org/git/gzip.git https://github.com/GitMirroring/gzip}; do
        rm -rf "$S"
        git -c advice.detachedHead=false clone -q --depth 1 --branch $tag "$url" "$S" 2>/dev/null &&
            [ "$(git -C "$S" rev-parse HEAD)" = $rev ] && break
        echo "build-gzip: no $tag ($rev) from $url, trying the next" >&2
        rm -rf "$S"
    done
    [ -d "$S" ] || { echo "build-gzip: couldn't get gzip's source" >&2; exit 1; }
fi

# gzip's programs: what automake would compile (gzip_SOURCES and version.c),
# every file with dos/config.h. A 486 runs it (vmdos's CPU=486 image).
cflags="-O2 -march=i486 -mtune=pentium -Wno-shift-count-overflow"
D=$port/dos
mkdir "$tmp/b"
cd "$tmp/b"
printf '#include <config.h>\n#include "version.h"\nchar const *Version = "%s";\n' $ver > version.c
printf 'extern char const *Version;\n' > version.h
{
    for f in bits deflate gzip inflate trees unlzh unlzw unpack unzip util zip; do
        ${p}gcc $cflags -DGZIP_VERSION="\"$ver\"" -I. -I"$D" -I"$D/include" -I"$S" \
            -c "$S/$f.c" -o $f.o || exit 1
    done
    for f in version.c "$D/gzip-dos.c"; do
        ${p}gcc $cflags -Wall -DGZIP_VERSION="\"$ver\"" -I. -I"$D" -I"$D/include" \
            -c "$f" -o "$(basename "$f" .c).o" || exit 1
    done
    ${p}gcc -o gzip.exe *.o
} > build.log 2>&1 || fail build.log
${p}strip gzip.exe

rm -rf "$out"
mkdir -p "$out"
if command -v upx > /dev/null; then
    upx -q --best -o "$out/GZIP.EXE" gzip.exe > /dev/null
else
    cp gzip.exe "$out/GZIP.EXE"
fi
cp "$out/GZIP.EXE" "$out/GUNZIP.EXE"
cp "$out/GZIP.EXE" "$out/ZCAT.EXE"
echo "build-gzip: $out: GZIP.EXE, GUNZIP.EXE, ZCAT.EXE ($(wc -c < "$out/GZIP.EXE") bytes each)"
