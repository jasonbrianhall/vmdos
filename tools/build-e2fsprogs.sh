#!/bin/sh
# Build e2fsprogs 1.47.4 for DOS (DJGPP): E2FSCK.EXE, MKE2FS.EXE and
# RESIZE2F.EXE (resize2fs) for C:\VMDOS\EXT4, third_party/e2fsprogs/README.vmdos.
# make runs it (into deps/e2fsprogs); nothing prebuilt is kept in git.
#   OUT=dir        where the .EXEs go (default deps/e2fsprogs)
#   DJGPP=dir      a DJGPP cross toolchain (bin/i586-pc-msdosdjgpp-gcc); else one
#                  on PATH, else tools/get-djgpp.sh fetches one into deps/djgpp
#   E2FSSRC=dir    a checkout of e2fsprogs' git to take the source from (else cloned)
#   E2FS_GIT=url   clone from here (default: kernel.org, then tytso's GitHub; the
#                  tag's commit is checked, so any mirror gives the same source)
# Needs git, patch, make, a host gcc; upx if there.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
port=$root/third_party/e2fsprogs
out=${OUT:-$root/deps/e2fsprogs}
tag=v1.47.4
rev=7ee1d505ef3b37831215f490411f346fe57e9053   # "Update release notes, etc., for the 1.47.4 release"
p=i586-pc-msdosdjgpp-
if [ -n "$DJGPP" ]; then PATH="$DJGPP/bin:$PATH"
elif ! command -v ${p}gcc > /dev/null; then
    sh "$root/tools/get-djgpp.sh" "$root/deps/djgpp"
    PATH="$root/deps/djgpp/bin:$PATH"
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/build-e2fsprogs.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# A failure: what failed and the end of the log; the whole log stays in
# deps/e2fsprogs-build.log.
fail() {
    mkdir -p "$root/deps"
    cp "$1" "$root/deps/e2fsprogs-build.log"
    grep -E ': (fatal )?error:|\*\*\*|: command not found|: No such file|cannot execute|undefined reference' "$1" | head -20
    echo "--- last lines of $root/deps/e2fsprogs-build.log:"
    tail -15 "$1"
    exit 1
}

S=$tmp/e2fsprogs
if [ -n "$E2FSSRC" ]; then
    git -C "$E2FSSRC" archive --prefix=e2fsprogs/ $rev | tar -x -C "$tmp"
else
    for url in ${E2FS_GIT:-https://git.kernel.org/pub/scm/fs/ext2/e2fsprogs.git https://github.com/tytso/e2fsprogs}; do
        rm -rf "$S"
        git -c advice.detachedHead=false clone -q --depth 1 --branch $tag "$url" "$S" 2>/dev/null &&
            [ "$(git -C "$S" rev-parse HEAD)" = $rev ] && break
        echo "build-e2fsprogs: no $tag ($rev) from $url, trying the next" >&2
        rm -rf "$S"
    done
    [ -d "$S" ] || { echo "build-e2fsprogs: couldn't get e2fsprogs' source" >&2; exit 1; }
fi
# One time for every file: a checkout writes them in no particular order, and
# a generated file a moment older than what it's made from has make try to
# remake it (with autotools).
find "$S" -exec touch -h -d '2000-01-01 00:00:00' {} +
patch -s -d "$S" -p1 < "$port/e2fsprogs-dos.patch"

# Configure for DOS: the bundled uuid and blkid, no threads, no NLS, none of
# the programs but these three. Every file gets dos/dose2fs.h first. DJGPP's
# C library has mallinfo but not its struct. A 486 runs them.
cflags="-O2 -march=i486 -mtune=pentium"
D=$port/dos
mkdir "$tmp/b"
cd "$tmp/b"
PKG_CONFIG=false "$S/configure" --host=i586-pc-msdosdjgpp --build="$(gcc -dumpmachine)" \
    --disable-nls --disable-uuidd --disable-fsck --disable-e2initrd-helper --disable-defrag \
    --disable-fuse2fs --disable-debugfs --disable-imager --disable-tls --disable-elf-shlibs \
    --disable-bsd-shlibs --without-pthread --without-libarchive --disable-backtrace \
    --without-udev-rules-dir --without-crond-dir --without-systemd-unit-dir \
    ac_cv_func_mallinfo=no ac_cv_func_mallinfo2=no \
    CPPFLAGS="-include $D/dose2fs.h -I$D/include" CFLAGS="$cflags" > configure.log 2>&1 || fail configure.log

# The libraries (not lib/ss, debugfs's), the LX devices (dos/lxdev.c), the
# programs; lxdev.c wraps main, open, lseek, llseek, fsync, time and gettimeofday.
j=$(nproc 2>/dev/null || echo 2)
wrap="-Wl,--wrap=main -Wl,--wrap=open -Wl,--wrap=lseek -Wl,--wrap=llseek -Wl,--wrap=fsync -Wl,--wrap=time -Wl,--wrap=gettimeofday"
{ make -j"$j" libs LIB_SUBDIRS="lib/et lib/e2p lib/uuid lib/blkid lib/support lib/ext2fs" &&
  ${p}gcc $cflags -Wall -c "$D/lxdev.c" -o lxdev.o &&
  make -C e2fsck -j"$j" e2fsck RDYNAMIC= LDFLAGS="$wrap" SYSLIBS="$tmp/b/lxdev.o" &&
  make -C misc -j"$j" mke2fs RDYNAMIC= LDFLAGS="$wrap" SYSLIBS="$tmp/b/lxdev.o" &&
  make -C resize -j"$j" resize2fs RDYNAMIC= LDFLAGS="$wrap" SYSLIBS="$tmp/b/lxdev.o"; } > build.log 2>&1 ||
    fail build.log

rm -rf "$out"
mkdir -p "$out"
for f in e2fsck/e2fsck:E2FSCK misc/mke2fs:MKE2FS resize/resize2fs:RESIZE2F; do
    ${p}strip -o "$tmp/x.exe" "${f%%:*}"
    if command -v upx > /dev/null; then
        upx -q --best -o "$out/${f##*:}.EXE" "$tmp/x.exe" > /dev/null
    else
        cp "$tmp/x.exe" "$out/${f##*:}.EXE"
    fi
    rm -f "$tmp/x.exe"
done
echo "build-e2fsprogs: $out: $(cd "$out" && ls | tr '\n' ' ')"
