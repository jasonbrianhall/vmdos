#!/bin/sh
# Build bzip2 1.0.8 for DOS (DJGPP): BZIP2.EXE, BUNZIP2.EXE and BZCAT.EXE (the
# same program; it goes by its name) for C:\BIN, third_party/bzip2/README.vmdos.
# make runs it (into deps/bzip2); nothing prebuilt is kept in git.
#   OUT=dir         where the .EXEs go (default deps/bzip2)
#   DJGPP=dir       a DJGPP cross toolchain (bin/i586-pc-msdosdjgpp-gcc); else one
#                   on PATH, else tools/get-djgpp.sh fetches one into deps/djgpp
#   BZIP2SRC=dir    a checkout of bzip2's git to take the source from (else cloned)
#   BZIP2_GIT=url   clone from here (default: sourceware, then libarchive's GitHub
#                   mirror; the tag's commit is checked, so any mirror gives the
#                   same source)
# Needs git; upx if there.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
port=$root/third_party/bzip2
out=${OUT:-$root/deps/bzip2}
tag=bzip2-1.0.8
rev=6a8690fc8d26c815e798c588f796eabe9d684cf0   # "Prepare for 1.0.8 release."
p=i586-pc-msdosdjgpp-
if [ -n "$DJGPP" ]; then PATH="$DJGPP/bin:$PATH"
elif ! command -v ${p}gcc > /dev/null; then
    sh "$root/tools/get-djgpp.sh" "$root/deps/djgpp"
    PATH="$root/deps/djgpp/bin:$PATH"
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/build-bzip2.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

fail() {
    mkdir -p "$root/deps"
    cp "$1" "$root/deps/bzip2-build.log"
    grep -E ': (fatal )?error:|\*\*\*|: command not found|: No such file|cannot execute|undefined reference' "$1" | head -20
    echo "--- last lines of $root/deps/bzip2-build.log:"
    tail -15 "$1"
    exit 1
}

S=$tmp/bzip2
if [ -n "$BZIP2SRC" ]; then
    git -C "$BZIP2SRC" archive --prefix=bzip2/ $rev | tar -x -C "$tmp"
else
    for url in ${BZIP2_GIT:-https://sourceware.org/git/bzip2.git https://github.com/libarchive/bzip2}; do
        rm -rf "$S"
        git -c advice.detachedHead=false clone -q --depth 1 --branch $tag "$url" "$S" 2>/dev/null &&
            [ "$(git -C "$S" rev-parse HEAD)" = $rev ] && break
        echo "build-bzip2: no $tag ($rev) from $url, trying the next" >&2
        rm -rf "$S"
    done
    [ -d "$S" ] || { echo "build-bzip2: couldn't get bzip2's source" >&2; exit 1; }
fi

# The program and libbzip2 as bzip2's Makefile has them, as on Unix (BZ_UNIX),
# with dos/bzip2-dos.c for binary stdin and stdout. A 486 runs it.
cflags="-O2 -march=i486 -mtune=pentium -Wall -Winline -fomit-frame-pointer"
mkdir "$tmp/b"
cd "$tmp/b"
{
    for f in blocksort huffman crctable randtable compress decompress bzlib bzip2; do
        ${p}gcc $cflags -c "$S/$f.c" -o $f.o || exit 1
    done
    ${p}gcc $cflags -c "$port/dos/bzip2-dos.c" -o bzip2-dos.o &&
    ${p}gcc -o bzip2.exe *.o
} > build.log 2>&1 || fail build.log
${p}strip bzip2.exe

rm -rf "$out"
mkdir -p "$out"
if command -v upx > /dev/null; then
    upx -q --best -o "$out/BZIP2.EXE" bzip2.exe > /dev/null
else
    cp bzip2.exe "$out/BZIP2.EXE"
fi
cp "$out/BZIP2.EXE" "$out/BUNZIP2.EXE"
cp "$out/BZIP2.EXE" "$out/BZCAT.EXE"
echo "build-bzip2: $out: BZIP2.EXE, BUNZIP2.EXE, BZCAT.EXE ($(wc -c < "$out/BZIP2.EXE") bytes each)"
