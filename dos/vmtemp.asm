; VMTEMP.COM: how hot the CPU is, how busy, and keeping it cool.
;   VMTEMP          temperature now and the highest, load, turbo, cooling
;   VMTEMP COOL     turbo off now: less heat, a little slower
;   VMTEMP AUTO     turbo off (and DOS slowed) only near the CPU's limit (as at boot)
;   VMTEMP OFF      vmdos leaves it to the CPU
;   VMTEMP 75       turbo off, then DOS slowed, to stay under about 75 C
;   VMTEMP REST 50  DOS halted half of the time, whatever the temperature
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
        mov bl, 2                       ; a number: the temperature
        cmp al, '9'
        ja .words
        cmp al, '0'
        jb usage
        call number
        jc usage
        cmp cx, 40
        jb usage
        cmp cx, 120
        ja usage
        jmp .do
.words: mov bx, words                   ; mode, the word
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
.end:   cmp cl, 3                       ; REST: its number
        je .rest
        lodsb                           ; and nothing after it
        cmp al, 13
        je .set
        cmp al, ' '
        je .end
        pop si
        jmp .word
.rest:  pop bx
        lodsb
        cmp al, ' '
        jne usage
        call number
        jc usage
        cmp cx, 90
        ja usage
        mov bl, 3
        jmp .do
.set:   pop si
        mov bl, 1
        mov ch, 0
.do:    mov ax, 5654h
        mov di, buf                     ; (an older vmdos takes 2 and 3 for 0)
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

;---- the number at SI, and nothing after it: CX; carry: it isn't one
number: xor cx, cx
        xor dx, dx                      ; digits
.next:  lodsb
        cmp al, ' '
        je .space
        cmp al, 13
        je .cr
        sub al, '0'
        cmp al, 9
        ja .bad
        cmp dl, 3
        jae .bad
        inc dx
        imul cx, cx, 10
        mov ah, 0
        add cx, ax
        jmp .next
.space: or dl, dl
        jz .next
.tail:  lodsb
        cmp al, ' '
        je .tail
        cmp al, 13
        jne .bad
.cr:    cmp dl, 1                       ; carry: no digits
        ret
.bad:   stc
        ret

notvm:  mov dx, msg_notvm
        jmp fail
usage:  mov dx, msg_usage
fail:   mov ah, 9
        int 21h
        mov ax, 4CFFh
        int 21h

words   db 0, 'AUTO', 0, 1, 'COOL', 0, 2, 'OFF', 0, 3, 'REST', 0, 0FFh
msg_notvm db 'VMTEMP: not running under vmdos (or a vmdos too old for VMTEMP)', 13, 10, '$'
msg_usage db 'VMTEMP          the CPU: temperature, load, turbo', 13, 10
          db 'VMTEMP COOL     turbo off: less heat, a little slower', 13, 10
          db 'VMTEMP AUTO     only when it gets hot (as at boot)', 13, 10
          db 'VMTEMP OFF      never', 13, 10
          db 'VMTEMP 75       stay under about 75 C (40 to 120)', 13, 10
          db 'VMTEMP REST 50  DOS halted 50% of the time (0 to 90)', 13, 10, '$'
%include "vmapi.inc"
temp    dw 0
buf:
