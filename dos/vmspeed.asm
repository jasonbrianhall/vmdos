; VMSPEED.COM: how fast vmdos runs DOS, for games that run too fast.
;   VMSPEED        show it            VMSPEED /?     the PCs it knows
;   VMSPEED 386    like a 386DX-33    VMSPEED DX2    like a 486DX2-66 ...
;   VMSPEED 5      5% of this PC's full speed (0.05, down to 0.001)
;   VMSPEED FULL   full speed (or 100)
; ERRORLEVEL 1: not understood, or not vmdos.
; Ctrl+Shift+F11 / Ctrl+Shift+F12 change it while a program runs.
; (INT 2Fh AX=5653h, CX = 'PC', BX = 0, ES:DI = 1 KB with the command line,
;  ended by CR: vmdos (src/vdev.c speed_text) does the work and gives the text
;  to print, CX = its length. For programs: CX = 'TP', EBX = thousandths of a
;  percent or 0 to ask; EAX = the speed. CX = 'HP': BX/AX hundredths. Neither:
;  permille. BX = 'VM' back.)
        cpu 386
        org 100h
        cld
        mov si, 81h
        mov di, buf
.copy:  lodsb
        stosb
        cmp al, 13
        jne .copy
        mov di, buf
        xor bx, bx
        mov ax, 5653h
        mov cx, 5043h                   ; 'PC'
        call vmapi
        cmp bx, 564Dh
        jne .novm
        cmp cx, 1024                    ; an older vmdos leaves CX alone
        ja .novm
        push ax
        mov ah, 40h                     ; write CX bytes to standard output
        mov bx, 1
        mov dx, buf
        int 21h
        pop ax
        mov ah, 4Ch
        int 21h
.novm:  mov dx, novm
        mov ah, 9
        int 21h
        mov ax, 4C01h
        int 21h

novm    db 'VMSPEED: not running under vmdos (or an older one)', 13, 10, '$'
%include "vmapi.inc"
buf:
