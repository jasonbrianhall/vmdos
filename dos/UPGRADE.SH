#!/bin/bash
# UPGRADE.SH (C:\VMDOS; type UPGRADE): gets the newest vmdos release from
# GitHub and puts it on this drive: only the kernel, or everything.
#
#   upgrade [kernel | full | drivers] [options]     (asks if neither is given)
#     kernel    only the kernel, with the driver modules built in
#     full      kernel, FreeDOS and the tools
#     drivers   full, with the kernel that has the driver modules built in
#     -s        only full releases (else pre-releases count too)
#     -y        no questions: keeps the files you edited
#     -f        even if this release is already installed
#     -4        the 486 build (chosen by itself where that is installed)
#     -d DIR    the vmdos drive's root (default: the one this file is on)
#
# Files you may have edited (FILES below) are compared with the copy the
# last release came with, in VMDOS\DEFAULTS: not edited, they are upgraded;
# edited, they stay as they are unless you say otherwise when the release
# has a newer one. Runs in DOS (bash, after STARTNET) and on Linux.
#
# So that a bad download, a damaged drive or a power cut can't leave a drive
# that doesn't boot: the drive's FAT is checked (FSCK, changing nothing)
# before anything is written, after a bad download, and at the end; the files
# that boot (BOOT below) are put in last, each written next to the old one,
# compared, then renamed; and VMDOS\UPGRADE.BAD is there while files are being
# replaced, so the next run knows to finish it and to keep the old kernel.
set -u

REPO="jasonbrianhall/vmdos"
API="${UPGRADE_API:-https://api.github.com/repos/$REPO}"     # (UPGRADE_API: for testing)

# path on the drive : its copy in VMDOS/DEFAULTS
FILES="AUTOEXEC.BAT:AUTOEXEC.DEF KDOSEXEC.BAT:KDOSEXEC.DEF FDCONFIG.SYS:FDCONFIG.DEF
STARTNET.BAT:STARTNET.DEF EFI/vmdos/vmdos.cfg:VMDOSCFG.DEF VMDOS/_VIMRC:_VIMRC.DEF
VMDOS/NET/LYNX.CFG:LYNX.DEF VMDOS/NET/OPENSSL.CNF:OPENSSL.DEF"
KERNEL="boot/vmdos.elf EFI/vmdos/vmdos.efi"
LOADERS="EFI/BOOT/BOOTX64.EFI EFI/Microsoft/Boot/bootmgfw.efi"
BOOT="COMMAND.COM KERNEL.SYS boot/grub/grub.cfg $LOADERS $KERNEL"

TMP=""; BADDISK=0
die() { echo; echo "UPGRADE: $*" >&2; exit 1; }
# Not on a damaged FAT: deleting files there frees clusters other files use.
cleanup() { [ -z "$TMP" ] || [ $BADDISK = 1 ] || rm -rf "$TMP"; }
# the same text, whichever line ends an editor left (in bash itself: starting
# a program for each file takes DOS seconds)
same() {
  local a b
  [ -f "$1" ] && [ -f "$2" ] || return 1
  IFS= read -r -d '' a < "$1"; IFS= read -r -d '' b < "$2"
  [ "${a//$'\r'/}" = "${b//$'\r'/}" ]
}
has() { case " $1 " in *" $2 "*) return 0 ;; esac; return 1; }
installed() { [ ! -f "$STATE" ] || sed -n "s/^$1 //p" "$STATE" | tr -d '\r'; }

# check_disk SAY [MB]: is the drive's file system sound (and has it MB free)?
# In DOS, by FSCK -n, which changes nothing; elsewhere nothing is checked.
check_disk() {
  local out free
  case "$ROOT" in [A-Za-z]:) ;; *) return 0 ;; esac
  [ -f "$ROOT/VMDOS/FSCK.EXE" ] || return 0
  echo "Checking drive $ROOT ..."
  if ! out=$("$ROOT/VMDOS/FSCK.EXE" -f -n "$ROOT" 2>&1); then
    BADDISK=1
    echo "$out" | tail -n 8
    die "drive $ROOT has file system errors. $1
Nothing more is written to it. Copy what you can't lose somewhere else, run
FSCK $ROOT (it asks before each repair), restart, and run UPGRADE again."
  fi
  free=$(echo "$out" | tr -d '\r' | sed -n 's/.* files, \([0-9]*\) KiB free.*/\1/p')
  [ -z "${2:-}" ] || [ -z "$free" ] || [ "$free" -ge $(($2 * 1024)) ] ||
    die "drive $ROOT has $((free / 1024)) MB free; this needs $2 MB. $1"
}

# put FILE: from TMP/boot into place. Written next to the old one, compared,
# then renamed: until then the old one is whole.
put() {
  local to="$ROOT/$1" d
  d=${to%/*}
  [ -f "$TMP/boot/$1" ] || return 0
  if [ -f "$to" ] && cmp -s "$TMP/boot/$1" "$to"; then return 0; fi
  mkdir -p "$d/" && cp "$TMP/boot/$1" "$d/UPGRADE.NEW" && cmp -s "$TMP/boot/$1" "$d/UPGRADE.NEW" ||
    { rm -f "$d/UPGRADE.NEW"; die "couldn't write $1 properly. The old one is still there. Don't restart: run UPGRADE again."; }
  mv -f "$d/UPGRADE.NEW" "$to" && cmp -s "$TMP/boot/$1" "$to" ||
    die "couldn't put $1 in place (the new one: ${d#"$ROOT"/}/UPGRADE.NEW). Don't restart: run UPGRADE again."
  echo "Installed $1."
}

fetch() {                                   # fetch FILE: from the release, checked
  local try
  for try in 1 2 3; do
    if fetch1 "$1"; then echo "Checksum OK."; return 0; fi
    check_disk "The download was damaged by that. Nothing was installed."
    rm -f "$TMP/$1"
    [ $try = 3 ] || echo "Trying again ..."
  done
  die "$1 didn't match the release's checksum three times. Nothing was changed."
}
fetch1() {
  echo "Downloading $1 ($TAG) ..."
  curl -fL --progress-bar -o "$TMP/$1" "$(sed -n "s#^$TAG $1 ##p" "$TMP/assets")" || die "the download failed. Nothing was changed."
  local want got
  want=$(tr -d '\r' < "$TMP/SHA256SUMS" | sed -n "s/^\([0-9a-f]*\) [ *]$1\$/\1/p")
  [ -n "$want" ] || die "the release has no checksum for $1. Nothing was changed."
  got=$(sha256sum "$TMP/$1"); got=${got%% *}
  [ "$want" != "$got" ] || return 0
  echo "$1 doesn't match the release's checksum."
  return 1
}

backup_kernel() {
  local f
  # the last run was cut short: the kernel there may be half of one, vmdos.old isn't
  [ ! -f "$BAD" ] || return 0
  for f in $KERNEL; do
    [ ! -f "$ROOT/$f" ] || { cp "$ROOT/$f" "$ROOT/${f%.*}.old" && cmp -s "$ROOT/$f" "$ROOT/${f%.*}.old"; } || die "no room to keep the old kernel. Nothing was changed."
  done
}

# Decide about the files you may have edited: SKIP (left alone) and, for
# those to replace, REPL. Everything is asked before anything is written.
config_files() {
  local p f d new ask="" mode a
  mkdir -p "$TMP/new"
  # shellcheck disable=SC2046
  unzip -o -q "$TMP/$ZIP" $(for p in $FILES; do echo "VMDOS/DEFAULTS/${p#*:}"; done) -d "$TMP/new" >/dev/null 2>&1
  for p in $FILES; do
    f=${p%%:*}; d=${p#*:}; new="$TMP/new/VMDOS/DEFAULTS/$d"
    if [ ! -f "$new" ]; then SKIP="$SKIP $f"                       # a release without them
    elif [ ! -f "$ROOT/$f" ]; then
      if [ -f "$ROOT/VMDOS/DEFAULTS/$d" ]; then SKIP="$SKIP $f"    # you deleted it
      else REPL="$REPL $p"; fi
    elif same "$ROOT/$f" "$new"; then SKIP="$SKIP $f"
    elif same "$ROOT/$f" "$ROOT/VMDOS/DEFAULTS/$d"; then REPL="$REPL $p"   # never edited
    elif same "$new" "$ROOT/VMDOS/DEFAULTS/$d"; then
      SKIP="$SKIP $f"; echo "Keeping your $f (this release has nothing new for it)."
    else ask="$ask $p"; fi
  done
  [ -n "$ask" ] || return 0
  echo
  echo "These files on your drive are not as this release has them:"
  for p in $ask; do echo "    ${p%%:*}"; done
  mode=k
  if [ "$YES" = 0 ]; then
    echo "Keep yours, or replace them with the release's (yours are saved as .OLD)?"
    read -r -p "  K = keep all (Enter), R = replace all, A = ask about each: " mode || mode=k
  fi
  for p in $ask; do
    f=${p%%:*}; a=$mode
    case "$mode" in [aA]*) read -r -p "  $f: keep yours? [Y/n] " a || a=y
                           case "$a" in [nN]*) a=r ;; *) a=k ;; esac ;; esac
    case "$a" in
      [rR]*) REPL="$REPL $p"; SAVE="$SAVE $p" ;;
      *) SKIP="$SKIP $f"; KEPT="$KEPT $p" ;;
    esac
  done
}

main() {
  local what="" stable=0 force=0 c a p f d t ok need cpu="" old
  YES=0; ROOT=""; SKIP=""; REPL=""; KEPT=""; SAVE=""
  while [ $# -gt 0 ]; do
    case "$1" in
      [kK][eE][rR][nN][eE][lL]) what=kernel ;;
      [fF][uU][lL][lL]) what=full ;;
      [dD][rR][iI][vV][eE][rR][sS]) what=drivers ;;
      -s) stable=1 ;; -y) YES=1 ;; -f) force=1 ;; -4) cpu=486 ;;
      -d) [ $# -gt 1 ] || die "-d wants a folder"; ROOT=$2; shift ;;
      *) sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
    esac
    shift
  done
  # In DOS, onto the drive: bash keeps its pipes' files in the current
  # directory, and shell=kernel's Z: can't be written
  case "$0" in [A-Za-z]:[/\\]*) f=${0//\\//}; cd "${f%/*}/.." || die "can't get to $f" ;; esac
  if [ -z "$ROOT" ]; then
    f=${0//\\//}
    case "$f" in */*) f=${f%/*} ;; *) f=. ;; esac
    ROOT=$(cd "$f/.." && pwd) || die "can't find the drive's root (give it with -d)"
  fi
  ROOT=${ROOT//\\//}; ROOT=${ROOT%/}
  [ -f "$ROOT/boot/vmdos.elf" ] || [ -f "$ROOT/EFI/vmdos/vmdos.efi" ] ||
    die "no vmdos kernel on ${ROOT:-/} (boot/vmdos.elf, EFI/vmdos/vmdos.efi)"
  STATE="$ROOT/VMDOS/UPGRADE.VER"; BAD="$ROOT/VMDOS/UPGRADE.BAD"
  PATH="$PATH:$ROOT/VMDOS/NET:$ROOT/VMDOS"
  for c in curl unzip sha256sum sed tr sort cp mv rm mkdir cmp grep strings tail; do
    command -v "$c" >/dev/null 2>&1 || die "$c isn't here (is its folder on the PATH?)"
  done
  if [ -z "$cpu" ] && [ -f "$ROOT/VMDOS/CPU.TXT" ]; then cpu=$(tr -d '\r\n ' < "$ROOT/VMDOS/CPU.TXT"); fi

  if [ -z "$what" ]; then
    echo "vmdos upgrade"
    echo
    if [ "$cpu" = 486 ]; then
      echo "  1  Kernel only (486)"
      echo "  2  Full upgrade: kernel, FreeDOS and the tools (486)"
    else
      echo "  1  Kernel only, with the drivers built in"
      echo "  2  Full upgrade: kernel, FreeDOS and the tools"
      echo "  3  Full upgrade, and the kernel with the drivers built in"
    fi
    echo "  Q  Quit"
    echo
    while [ -z "$what" ]; do
      read -r -p "Your choice: " a || exit 0
      case "$a" in
        1) what=kernel ;; 2) what=full ;; 3) [ "$cpu" = 486 ] || what=drivers ;;
        [qQ]*) exit 0 ;;
      esac
    done
  fi

  ZIP=vmdos-update.zip; KZIP=vmdos-drivers.zip
  if [ "$cpu" = 486 ]; then                 # the kernel with the drivers is for a Pentium Pro and up
    ZIP=vmdos-update-486.zip; KZIP=$ZIP
    [ "$what" != drivers ] || what=full
  fi
  case "$what" in kernel) need=$KZIP ;; full) need=$ZIP ;; *) need="$ZIP $KZIP" ;; esac

  case "$what" in kernel) a=60 ;; *) a=160 ;; esac
  check_disk "Nothing was changed." $a

  # On the drive itself: 8.3 names, and room for the big zip
  TMP="$ROOT/UPGRADE.TMP"
  trap cleanup EXIT
  rm -rf "$TMP"; mkdir "$TMP" || die "can't write to ${ROOT:-/}"

  echo; echo "Looking for the newest release ..."
  a="$API/releases?per_page=30"; [ $stable = 0 ] || a="$API/releases/latest"
  curl -fsSL -o "$TMP/json" -H "Accept: application/vnd.github+json" "$a" ||
    die "can't reach GitHub. In DOS, run STARTNET (or VMWIFI for wireless) first, and check the date."
  # "tag asset url" lines
  tr ',{}' '\n\n\n' < "$TMP/json" | tr -d '\r' |
    sed -n 's#^ *"browser_download_url": *"\(.*/download/\([^/"]*\)/\([^/"]*\)\)".*#\2 \3 \1#p' > "$TMP/assets"
  # by tag: GitHub's order isn't reliable; v20261223 < v20261223a < v20261223b
  TAG=""
  for t in $(sed 's/ .*//' "$TMP/assets" | LC_ALL=C sort -r -u); do
    ok=1; a=$(sed -n "s#^$t \([^ ]*\) .*#\1#p" "$TMP/assets" | tr '\n' ' ')
    for f in $need SHA256SUMS; do has "$a" "$f" || ok=0; done
    [ $ok = 0 ] || { TAG=$t; break; }
  done
  [ -n "$TAG" ] || die "no release has $need"

  # what's installed: "kernel TAG KIND" and "full TAG"
  case "$what" in
    kernel) old=$(installed kernel); a="$TAG $KZIP" ;;
    full) old="$(installed full) $(installed kernel)"; a="$TAG $TAG $ZIP" ;;
    *) old="$(installed full) $(installed kernel)"; a="$TAG $TAG $KZIP" ;;
  esac
  if [ "$old" = "$a" ] && [ $force = 0 ] && [ ! -f "$BAD" ]; then
    echo "Already up to date: $TAG. (UPGRADE $what -f installs it again.)"; exit 0
  fi
  echo "Newest release: $TAG"
  curl -fsSL -o "$TMP/SHA256SUMS" "$(sed -n "s#^$TAG SHA256SUMS ##p" "$TMP/assets")" || die "can't get the release's checksums"
  for f in $need; do fetch "$f"; done

  if [ "$what" != kernel ]; then
    config_files
    # Your network settings are never asked about: DHCP and VMTCP write them
    [ ! -f "$ROOT/VMDOS/NET/VMTCP.CFG" ] || SKIP="$SKIP VMDOS/NET/VMTCP.CFG"
  fi

  # What boots, unpacked first: nothing is replaced unless all of it is good
  mkdir "$TMP/boot"
  if [ "$what" != kernel ]; then
    # shellcheck disable=SC2086
    unzip -o -q "$TMP/$ZIP" $BOOT -d "$TMP/boot"
    case $? in 0|11) ;; *) die "couldn't unpack the release (disk full?). Nothing was changed." ;; esac   # 11: a release without one of them
  fi
  if [ "$what" != full ]; then
    # shellcheck disable=SC2086
    unzip -o -q "$TMP/$KZIP" $KERNEL -d "$TMP/boot" || die "couldn't unpack the kernel (disk full?). Nothing was changed."
  fi
  for f in $LOADERS; do                     # another system's (Windows' boot manager, on a shared EFI partition)
    if [ -f "$TMP/boot/$f" ] && [ -f "$ROOT/$f" ] && ! strings "$ROOT/$f" | grep vmdos >/dev/null; then
      rm -f "$TMP/boot/$f"; echo "Leaving $f alone: it isn't vmdos's."
    fi
  done

  echo; echo "Installing: don't turn the PC off ..."
  backup_kernel
  for p in $SAVE; do                        # next to it, by its DEFAULTS name (vmdos.old is the kernel's)
    f=${p%%:*}; d=${p#*:}; a=${f%"${f##*/}"}${d%.*}.OLD
    cp "$ROOT/$f" "$ROOT/$a" || die "no room to save your $f. Nothing was changed."
    echo "Your $f is saved as $a."
  done
  echo "$TAG" > "$BAD" || die "can't write to $ROOT. Nothing was changed."
  if [ "$what" != kernel ]; then
    # these before VMDOS\DEFAULTS is: cut short, the next run still finds them old
    for p in $REPL; do
      f=${p%%:*}; d=${p#*:}
      cp "$TMP/new/VMDOS/DEFAULTS/$d" "$ROOT/$f" || die "couldn't write $f"
      echo "Replaced $f."
    done
    unzip -l "$TMP/$ZIP" > "$TMP/list"; a=""
    IFS= read -r -d '' t < "$TMP/list"; t=${t//$'\r'/}
    for f in $SKIP $BOOT; do case "$t" in *" $f"$'\n'*) a="$a $f" ;; esac; done
    [ -z "$a" ] || a="-x$a"
    # shellcheck disable=SC2086
    unzip -o "$TMP/$ZIP" -d "$ROOT/" $a ||
      die "couldn't write everything (disk full?). The kernel is still the old one. Make room and run UPGRADE again."
  fi
  for f in $BOOT; do put "$f"; done
  a=$(installed full)
  [ "$what" = kernel ] || a=$TAG
  { [ -z "$a" ] || echo "full $a"
    case "$what" in full) echo "kernel $TAG $ZIP" ;; *) echo "kernel $TAG $KZIP" ;; esac
  } > "$TMP/ver" && cp "$TMP/ver" "$STATE" && rm -f "$BAD"
  rm -rf "$TMP"
  check_disk "The new files are in, but don't trust them until it's repaired."

  if [ -n "$KEPT" ]; then
    echo; echo "Kept your own files. The release's, to compare:"
    for p in $KEPT; do echo "    ${p%%:*}: VMDOS/DEFAULTS/${p#*:}"; done
  fi
  echo; echo "Upgraded to $TAG. Restart the PC to use it. In DOS type REBOOT:
it writes everything to the disk first; the power button or a reset doesn't."
}

# All of the file is read before it runs: the upgrade replaces it.
main "$@"; exit
