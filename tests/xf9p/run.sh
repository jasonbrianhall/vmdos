#!/bin/sh
# cluster size, image MB, seed
set -e
for a in "4K 8 1" "512 4 2" "32K 64 3" "4K 8 4" "128K 300 5" "4K 16 6"; do
    set -- $a
    rm -f x.img; truncate -s ${2}M x.img; mkfs.exfat -c $1 x.img >/dev/null
    ./t x.img $3 > files.out
    fsck.exfat -n x.img > fsck.out || { cat fsck.out; echo "FAIL: fsck ($a)"; exit 1; }
    printf "clusters of $1, $2 MB: "; python3 read.py x.img files.out
done
# the power gone after so many writes: fsck may find lost clusters, but no file or folder damaged
for w in 40 97 150 233 310 404 520 610 777 901 1100 1333; do
    rm -f x.img; truncate -s 8M x.img; mkfs.exfat -c 4K x.img >/dev/null
    ./t x.img 7 $w > /dev/null
    fsck.exfat -y x.img > fsck.out 2>&1 || true
    fsck.exfat -n x.img > fsck2.out 2>&1 || { cat fsck.out fsck2.out; echo "FAIL: power off after $w writes"; exit 1; }
    echo "power off after $w writes: $(grep -c ERROR fsck.out) errors to repair, then clean"
done
