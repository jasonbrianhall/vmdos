; VMPOWER.COM: how much battery the laptop has left.
;   VMPOWER         each battery's charge, time left, and the AC adapter
;   VMPOWER /V      capacity now and when new, power, voltage, cycles too
; ERRORLEVEL 0 when a battery was read, 1 when not (none, or not vmdos).
; The first one takes a moment: vmdos runs the firmware's ACPI code then.
; (INT 2Fh AX=5655h, src/battery.c: BH = flags, EDX = position, CX = size of
;  the buffer at ES:DI; returns CX = bytes, EDX = next position, AX = the
;  batteries read, BX = 'VM'.)
        cpu 386
        org 100h

BUFSZ   equ 1024

        mov si, 81h
.opt:   lodsb
        cmp al, ' '
        je .opt
        cmp al, 9
        je .opt
        cmp al, 13
        je dump
        cmp al, '/'
        je .sw
        cmp al, '-'
        jne usage
.sw:    lodsb
        or al, 20h
        cmp al, 'v'
        jne usage
        or byte [flags], 1
        jmp .opt

dump:   xor edx, edx
        mov byte [first], 1
.next:  push cs
        pop es
        mov di, buf
        mov cx, BUFSZ
        mov bh, [flags]
        mov ax, 5655h
        call vmapi
        cmp byte [first], 0
        je .got
        cmp bx, 564Dh                   ; 'VM'
        jne notvm
        mov byte [first], 0
        mov [found], ax
.got:   jcxz .done
        push edx
        mov ah, 40h                     ; write CX bytes to standard output
        mov bx, 1
        mov dx, buf
        int 21h
        pop edx
        jc .done
        jmp .next
.done:  cmp word [found], 1             ; none read: errorlevel 1
        mov ax, 4C00h
        adc al, 0
        int 21h

notvm:  mov dx, msg_notvm
        jmp fail
usage:  mov dx, msg_usage
fail:   mov ah, 9
        int 21h
        mov ax, 4C01h
        int 21h

msg_notvm db 'VMPOWER: not running under vmdos (or a vmdos too old for VMPOWER)', 13, 10, '$'
msg_usage db 'VMPOWER [/V]   how much battery is left', 13, 10
          db '  /V   capacity now and when new, power, voltage, cycles', 13, 10, '$'
%include "vmapi.inc"
first   db 0
flags   db 0
found   dw 0
buf:
