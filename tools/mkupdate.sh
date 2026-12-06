#!/bin/bash
# mkupdate.sh IMG ZIP: the update zip for a release. Every file on IMG's FAT
# partition (esp.img, the partition at 1 MiB), except the ones you edit
# yourself, so unzipping it onto an existing stick's root (C:\) and
# overwriting updates vmdos and FreeDOS but keeps your settings, games and
# other files. Left out: the same files mkdisk.py --update keeps (its KEEP).
#
# Not in the zip (not files): GRUB's legacy BIOS boot code in the MBR and the
# sectors before the partition. It carries GRUB's modules and only reads
# /boot/grub/grub.cfg (which is in the zip), so it only needs rewriting if
# the GRUB modules change; then write the whole image instead.
set -euo pipefail
img=$1 zip=$2
keep='AUTOEXEC.BAT KDOSEXEC.BAT FDCONFIG.SYS CUSTOM.CFG VMTCP.CFG _VIMRC'   # tools/mkdisk.py KEEP

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export MTOOLS_SKIP_CHECK=1
mkdir "$tmp/root"
# every entry at the root, hidden and system ones too (mdir -a), then each
# with what's under it (mcopy -s); long names as they are on the disk
mdir -a -b -i "$img@@1M" ::/ | while IFS= read -r p; do
  mcopy -s -n -m -i "$img@@1M" "$p" "$tmp/root/"
done

for f in $keep; do
  find "$tmp/root" -iname "$f" -print -delete | sed "s#^$tmp/root/#not in the zip (yours): #"
done

out=$(realpath -m "$zip")
rm -f "$out"
(cd "$tmp/root" && zip -q -r -X -D -9 "$out" .)
unzip -l "$out" | tail -1
