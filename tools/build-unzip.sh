#!/bin/sh
# Build Info-ZIP UnZip 6.0 for DOS with DJGPP (32-bit, long file names, Unix
# paths): UNZIP.EXE for C:\BIN, third_party/unzip/README.vmdos. make runs it
# (into deps/unzip); nothing prebuilt is kept in git.
#   OUT=dir         where UNZIP.EXE goes (default deps/unzip)
#   DJGPP=dir       a DJGPP cross toolchain (bin/i586-pc-msdosdjgpp-gcc); else one
#                   on PATH, else tools/get-djgpp.sh fetches one into deps/djgpp
#   UNZIPSRC=dir    an UnZip 6.0 source tree (unzip60/) to build from (else
#                   cloned; its files are checked against the pinned tree)
#   UNZIP_GIT=url   clone from here (default: kevin1024/infozip-dos16-builds,
#                   which keeps the pristine Info-ZIP source in src/unzip60, the
#                   same place C:\VMDOS's 16-bit UNZIP.EXE comes from)
# Needs git, patch; upx if there.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
port=$root/third_party/unzip
out=${OUT:-$root/deps/unzip}
rev=0261a3ff725a5f48f0ad17f897d960d96968a10d    # infozip-dos16-builds
tree=b5a05f998ab5086b4f129d7bc01eef7c81819016   # its src/unzip60: UnZip 6.0
p=i586-pc-msdosdjgpp-
if [ -n "$DJGPP" ]; then PATH="$DJGPP/bin:$PATH"
elif ! command -v ${p}gcc > /dev/null; then
    sh "$root/tools/get-djgpp.sh" "$root/deps/djgpp"
    PATH="$root/deps/djgpp/bin:$PATH"
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/build-unzip.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

fail() {
    mkdir -p "$root/deps"
    cp "$1" "$root/deps/unzip-build.log"
    grep -E ': (fatal )?error:|\*\*\*|: command not found|: No such file|cannot execute|undefined reference|multiple definition' "$1" | head -20
    echo "--- last lines of $root/deps/unzip-build.log:"
    tail -15 "$1"
    exit 1
}

S=$tmp/unzip60
if [ -n "$UNZIPSRC" ]; then
    cp -r "$UNZIPSRC" "$S"
else
    for url in ${UNZIP_GIT:-https://github.com/kevin1024/infozip-dos16-builds}; do
        rm -rf "$tmp/git"
        git clone -q "$url" "$tmp/git" 2>/dev/null &&
            [ "$(git -C "$tmp/git" rev-parse "$rev:src/unzip60" 2>/dev/null)" = $tree ] && break
        echo "build-unzip: no UnZip 6.0 tree $tree from $url, trying the next" >&2
        rm -rf "$tmp/git"
    done
    [ -d "$tmp/git" ] || { echo "build-unzip: couldn't get UnZip's source" >&2; exit 1; }
    git -C "$tmp/git" archive $rev:src/unzip60 --prefix=unzip60/ | tar -x -C "$tmp"
fi
patch -s -d "$S" -p1 < "$port/unzip-djgpp.patch"

# msdos/makefile.dj2's unzip.exe: the portable sources and msdos/msdos.c, with
# long file names (USE_VFAT: DOSLFN's, when it's loaded) and C's CRC (no
# crc_gcc.S: one file less, and a 486 doesn't notice). A 486 runs it.
cflags="-O2 -march=i486 -mtune=pentium -Wno-implicit-int -Wno-implicit-function-declaration"
mkdir "$tmp/b"
cd "$tmp/b"
{
    for f in unzip crc32 crypt envargs explode extract fileio globals inflate list \
             match process ttyio ubz2err unreduce unshrink zipinfo msdos/msdos; do
        ${p}gcc $cflags -I"$S" -DDOS -DUSE_VFAT -c "$S/$f.c" -o "$(basename $f).o" || exit 1
    done
    ${p}gcc -o unzip.exe *.o
} > build.log 2>&1 || fail build.log
${p}strip unzip.exe

rm -rf "$out"
mkdir -p "$out"
if command -v upx > /dev/null; then
    upx -q --best -o "$out/UNZIP.EXE" unzip.exe > /dev/null
else
    cp unzip.exe "$out/UNZIP.EXE"
fi
echo "build-unzip: $out/UNZIP.EXE ($(wc -c < "$out/UNZIP.EXE") bytes)"
