; WINMOUSE.COM: sets a PS/2 BIOS mouse handler (INT 15h C207h) that is an
; invalid opcode, as Windows 3.x does, and ends without taking it back.
; WINTAKE T, WINMOUSE, WINTAKE U, then move the mouse: DOS has to go on.
; Build: nasm -f bin -o WINMOUSE.COM winmouse.asm
        org 0x100
        cpu 386
        mov ax, 0xC205          ; initialize, 3-byte packets
        mov bh, 3
        int 0x15
        push cs
        pop es
        mov bx, bad
        mov ax, 0xC207
        int 0x15
        mov ax, 0xC200          ; enable
        mov bh, 1
        int 0x15
        mov dx, msg
        jnc .ok
        mov dx, no
.ok:    mov ah, 9
        int 0x21
        mov ax, 0x4C00
        int 0x21
bad:    db 0x63, 0x80, 0xFC, 0x90, 0x72, 0x11, 0x74, 0x08
msg:    db "mouse handler set", 13, 10, "$"
no:     db "no PS/2 mouse", 13, 10, "$"
