; VMXMS.SYS - makes vmdos's built-in XMS driver visible the way HIMEM is:
; a device named XMSXXXX0 that hooks INT 2Fh (AX=4300h/4310h). The XMS
; functions themselves run in the vmdos monitor. Load it first:
;   DEVICE=C:\VMDOS\VMXMS.SYS
; It is also what Windows 3.x talks to when it starts and ends (INT 2Fh
; AX=1605h/1606h, as the Windows 3.1 Device Driver Adaptation Guide has it):
; vmdos keeps DOS in virtual-8086 mode, Windows wants the CPU in real mode.
; vmdos then moves DOS, as it is, into its virtual machine (src/hv.c; AMD-V
; or VT-x), and back when Windows ends.
; Build: nasm -f bin -o VMXMS.SYS vmxms.asm
        org 0

header: dd -1                   ; next driver
        dw 0x8000               ; character device
        dw strategy
        dw interrupt
        db "XMSXXXX0"

req:    dd 0
old2f:  dd 0
entry:  dd 0                    ; the monitor's XMS entry point

int2f:  cmp ax, 0x1605
        je win_start
        cmp ax, 0x1606
        je win_end
        cmp ax, 0x4300
        jne .e
        mov al, 0x80
        iret
.e:     cmp ax, 0x4310
        jne .chain
        les bx, [cs:entry]
        iret
.chain: cmp ax, 0x4308                  ; which way A20 is switched, as HIMEM tells:
        je .a20                         ; 2 = port 92h. (Not 4309h, the handle table: vmdos's
        jmp far [cs:old2f]              ; blocks aren't at addresses Windows could take over)
.a20:   mov al, 0x43
        mov bx, 0x0002
        iret

win_old2f equ old2f
stub2f: dw 0, 0xF000
%include "winhook.inc"

strategy:
        mov [cs:req], bx
        mov [cs:req+2], es
        retf

interrupt:
        push ax
        push bx
        push es
        les bx, [cs:req]
        cmp byte [es:bx+2], 0           ; INIT?
        jne .unknown
        mov word [es:bx+3], 0x0100      ; status: done
        mov word [es:bx+14], resident_end
        mov [es:bx+16], cs
        call init
        jnc .out
        mov word [es:bx+14], 0          ; no XMS here (vmdos noxms, or not vmdos): don't stay
        jmp .out
.unknown:
        mov word [es:bx+3], 0x8103      ; done, error: unknown command
.out:   pop es
        pop bx
        pop ax
        retf

resident_end:

; ---- discarded after INIT ----
init:   push ds
        push dx
        push cs
        pop ds
        mov ax, 0x4300                  ; is there XMS? (vmdos's noxms hides it)
        int 0x2F
        cmp al, 0x80
        je .xms
        mov dx, msg_none
        mov ah, 9
        int 0x21
        pop dx
        pop ds
        stc
        ret
.xms:   mov ax, 0x4310                  ; the monitor answers this at the INT trap
        int 0x2F
        mov [entry], bx
        mov [entry+2], es
        mov ax, 0xF000                  ; the INT 2Fh stub's offset, in the BIOS's own vector table
        mov es, ax
        mov ax, [es:0x2F * 2]
        mov [stub2f], ax
        mov ax, 0x352F
        int 0x21
        mov [old2f], bx
        mov [old2f+2], es
        mov dx, int2f
        mov ax, 0x252F
        int 0x21
        mov dx, msg
        mov ah, 9
        int 0x21
        pop dx
        pop ds
        clc
        ret
msg:    db "vmdos XMS 3.0 (HMA, extended memory, UMBs)", 13, 10, "$"
msg_none: db "vmdos XMS: hidden (noxms), not loaded", 13, 10, "$"
