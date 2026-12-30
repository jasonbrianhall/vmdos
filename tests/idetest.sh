#!/bin/sh
# Builds IDETEST.COM (tests/idetest.c) and, given a disk image, runs it without
# DOS on QEMU's own IDE disk; its lines come out here. IDETEST.COM in vmdos
# with a copy of the same image has to print the same.
#   tests/idetest.sh IDETEST.COM [disk.img]      (a copy of the image is used)
# The image needs an MBR with a partition of more than 1300 sectors.
set -e
src=$(cd "$(dirname "$0")" && pwd)/idetest.c
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
gcc -m16 -march=i386 -Os -w -Wa,-W -ffreestanding -fno-delete-null-pointer-checks -fno-pic -fno-stack-protector \
    -fcf-protection=none -fno-asynchronous-unwind-tables -nostdlib -c "$src" -o "$tmp/t.o"
cat > "$tmp/t.ld" <<L
SECTIONS { . = 0x100; .a : { *(.start) *(.text*) *(.rodata*) *(.data*) } .bss : { *(.bss*) *(COMMON) }
  /DISCARD/ : { *(.note*) *(.comment*) *(.eh*) } }
L
ld -m elf_i386 -T "$tmp/t.ld" "$tmp/t.o" -o "$tmp/t.elf" 2>/dev/null
objcopy -O binary -j .a "$tmp/t.elf" "$1"
[ -n "$2" ] || exit 0
cat > "$tmp/b.asm" <<A
        org 0x7C00                      ; sectors 2-18 of the floppy to 2000:0100, the rest cleared
        cli
        xor ax, ax
        mov ss, ax
        mov sp, 0x7C00
        mov ax, 0x2000
        mov es, ax
        mov ds, ax
        sti
        xor dx, dx
        mov ax, 0x0211
        mov cx, 2
        mov bx, 0x100
        int 0x13
        mov word [0], 0                 ; no PSP: no DOS
        cld
        mov di, 0x100 + 17*512
        mov cx, 0xF000 - 0x100 - 17*512
        xor al, al
        rep stosb
        jmp 0x2000:0x100
        times 510 - (\$ - \$\$) db 0
        dw 0xAA55
A
nasm -f bin -o "$tmp/f.img" "$tmp/b.asm"
cat "$1" >> "$tmp/f.img"; truncate -s 1440K "$tmp/f.img"
cp "$2" "$tmp/d.img"
timeout 30 ${QEMU:-qemu-system-x86_64} -m 64 -net none -display none -drive if=floppy,file="$tmp/f.img",format=raw -boot a \
    -drive if=ide,file="$tmp/d.img",format=raw -serial file:"$tmp/out" >/dev/null 2>&1 || true
cat "$tmp/out"
