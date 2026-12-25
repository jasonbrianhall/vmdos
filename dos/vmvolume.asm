; VMVOLUME.COM: set or show vmdos's sound volume, for AUTOEXEC.BAT.
;   VMVOLUME 40     40% (and sound on, if it was muted)
;   VMVOLUME MUTE   no sound (OFF does the same)
;   VMVOLUME ON     sound again, at the volume it had (UNMUTE too)
;   VMVOLUME        show the volume
; The same volume as Ctrl+Shift+F3 / F4 (down / up 10%) and F5 (mute);
; volume=N on vmdos's command line sets it at boot.
; (INT 2Fh AX=5642h BX=6: CX = volume 0-100 or FFFFh to keep, DX = 1 mute,
;  0 sound on, FFFFh keep; returns AX = volume, CX = 1 if muted, BX = 'VM'.)
        org 100h
        mov cx, 0FFFFh                  ; keep the volume
        mov dx, 0FFFFh                  ; and the mute
        mov si, 81h
.skip:  lodsb
        cmp al, ' '
        je .skip
        cmp al, 9
        je .skip
        cmp al, 13
        je .call                        ; nothing: just show it
        cmp al, '0'
        jb .word
        cmp al, '9'
        ja .word
        xor cx, cx                      ; a number: the volume
.num:   sub al, '0'
        cbw
        xchg ax, cx
        mov bx, 10
        push dx
        mul bx
        pop dx
        add cx, ax
        cmp cx, 100
        jbe .next
        mov cx, 100                     ; more than 100%: 100%
.next:  lodsb
        cmp al, '0'
        jb .numend
        cmp al, '9'
        jbe .num
.numend:
        cmp al, '%'
        je .on
        cmp al, ' '
        jbe .on
        jmp usage
.on:    xor dx, dx                      ; a volume turns the sound on
        jmp .call
.word:  dec si                          ; MUTE / OFF / ON / UNMUTE
        mov di, w_mute
        call word_is
        je .mute
        mov di, w_off
        call word_is
        je .mute
        mov di, w_on
        call word_is
        je .on
        mov di, w_unmute
        call word_is
        je .on
        jmp usage
.mute:  mov dx, 1
.call:  mov ax, 5642h
        mov bx, 6
        call vmapi
        cmp bx, 564Dh
        jne novm
        push cx
        push ax
        mov dx, msg
        mov ah, 9
        int 21h
        pop ax
        call pnum
        mov dx, pct
        mov ah, 9
        int 21h
        pop cx
        mov dx, unmuted
        jcxz .say
        mov dx, muted
.say:   mov ah, 9
        int 21h
        mov ax, 4C00h
        int 21h

novm:   mov dx, s_novm
        mov ah, 9
        int 21h
        mov ax, 4C01h
        int 21h

usage:  mov dx, s_usage
        mov ah, 9
        int 21h
        mov ax, 4C01h
        int 21h

; Is the word at SI (either case, ending at a blank or the end) the one
; at DI (upper case, 0-ended)? ZF if so, SI then past it; else SI unchanged.
word_is:
        push si
.c:     mov al, [di]
        or al, al
        jz .end
        mov ah, [si]
        cmp ah, 'a'
        jb .up
        cmp ah, 'z'
        ja .up
        sub ah, 20h
.up:    cmp ah, al
        jne .no
        inc si
        inc di
        jmp .c
.end:   cmp byte [si], ' '              ; the whole word, not a longer one
        ja .no
        pop ax                          ; (the old SI)
        xor ax, ax                      ; ZF
        ret
.no:    pop si
        or sp, sp                       ; NZ
        ret

pnum:   xor cx, cx                      ; print AX in decimal
.d:     xor dx, dx
        mov bx, 10
        div bx
        push dx
        inc cx
        or ax, ax
        jnz .d
.o:     pop dx
        add dl, '0'
        mov ah, 2
        int 21h
        loop .o
        ret

w_mute   db 'MUTE', 0
w_off    db 'OFF', 0
w_on     db 'ON', 0
w_unmute db 'UNMUTE', 0
msg      db 'vmdos volume: $'
pct      db '%$'
unmuted  db ' (Ctrl+Shift+F3 down, F4 up, F5 mute)', 13, 10, '$'
muted    db ', muted (VMVOLUME ON or Ctrl+Shift+F5: sound again)', 13, 10, '$'
s_novm   db 'VMVOLUME: not running under vmdos', 13, 10, '$'
s_usage  db 'VMVOLUME [percent | MUTE | ON]   e.g. VMVOLUME 40 in AUTOEXEC.BAT', 13, 10
         db '  (or volume=40 on vmdos', 27h, 's command line)', 13, 10, '$'
%include "vmapi.inc"
