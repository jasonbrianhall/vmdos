; VMTEMP.COM: how hot the CPU is, how busy, and keeping it cool.
;   VMTEMP          temperature now and the highest, load, turbo, cooling
;   VMTEMP COOL     turbo off now: less heat, a little slower
;   VMTEMP AUTO     turbo off (and DOS slowed) only near the CPU's limit (as at boot)
;   VMTEMP OFF      vmdos leaves it to the CPU
; ERRORLEVEL: the temperature in C (0: can't tell, 255: not vmdos, or usage).
; (INT 2Fh AX=5654h, src/thermal.c)
        cpu 386
        org 100h

BUFSZ   equ 1024

        cld
        mov si, 81h
.skip:  lodsb
        cmp al, ' '
        je .skip
        cmp al, 9
        je .skip
        cmp al, '/'
        je .skip
        cmp al, 13
        je dump
        dec si
        mov bx, words                   ; mode, the word
.word:  mov cl, [bx]
        cmp cl, 0FFh
        je usage
        inc bx
        push si
.cmp:   mov ah, [bx]
        inc bx
        or ah, ah
        jz .end
        lodsb
        and al, 0DFh
        cmp al, ah
        je .cmp
.no:    cmp byte [bx - 1], 0            ; on to the next word
        je .next
        inc bx
        jmp .no
.next:  pop si
        jmp .word
.end:   lodsb                           ; and nothing after it
        cmp al, 13
        je .set
        cmp al, ' '
        je .end
        pop si
        jmp .word
.set:   pop si
        mov ax, 5654h
        mov bl, 1
        mov ch, 0
        call vmapi
        cmp bx, 564Dh
        jne notvm

dump:   xor edx, edx
.next:  mov di, buf
        mov cx, BUFSZ
        mov ax, 5654h
        mov bl, 0
        call vmapi
        cmp bx, 564Dh                   ; 'VM'
        jne notvm
        mov [temp], ax
        jcxz .done
        push edx
        mov ah, 40h                     ; write CX bytes to standard output
        mov bx, 1
        mov dx, buf
        int 21h
        pop edx
        jnc .next
.done:  mov ax, [temp]
        or ax, ax
        jns .exit                       ; 8000h: can't tell
        xor ax, ax
.exit:  mov ah, 4Ch
        int 21h

notvm:  mov dx, msg_notvm
        jmp fail
usage:  mov dx, msg_usage
fail:   mov ah, 9
        int 21h
        mov ax, 4CFFh
        int 21h

words   db 0, 'AUTO', 0, 1, 'COOL', 0, 2, 'OFF', 0, 0FFh
msg_notvm db 'VMTEMP: not running under vmdos (or a vmdos too old for VMTEMP)', 13, 10, '$'
msg_usage db 'VMTEMP          the CPU: temperature, load, turbo', 13, 10
          db 'VMTEMP COOL     turbo off: less heat, a little slower', 13, 10
          db 'VMTEMP AUTO     only when it gets hot (as at boot)', 13, 10
          db 'VMTEMP OFF      never', 13, 10, '$'
%include "vmapi.inc"
temp    dw 0
buf:
