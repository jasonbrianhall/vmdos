; WINVM.COM: packet drivers and Windows 3.x's DOS boxes, without Windows.
; Resident, it is what a TSR loaded before Windows sees: programs run in "box
; 2" (INT 2Fh AX=1683h), but the packet IRQ comes in "box 1", where the
; program isn't: its first 64 KB are 63h bytes meanwhile. AX=1685h, "switch to
; that box and call me", is done once the IRQ's handler has returned.
; VMPKT, WINVM, then PING host: the answers have to come.
; Build: nasm -f bin -o WINVM.COM winvm.asm
        org 0x100
        cpu 386
        jmp install
box     dw 2
ask     dw 0                            ; the box to call in, 0 none
cb      dd 0
n_sw    dw 0
old2f   dd 0
old72   dd 0
save    dw 0                            ; segment of 64 KB
prog    dw 0
o_ss    dw 0
o_sp    dw 0

int2f:  cmp ax, 0x1683
        je .id
        cmp ax, 0x1685
        je .call
        jmp far [cs:old2f]
.id:    mov bx, [cs:box]
        iret
.call:  push bp
        mov bp, sp
        and byte [bp + 6], 0xFE
        cmp bx, 2
        je .ok
        or byte [bp + 6], 1
        pop bp
        mov ax, 1
        iret
.ok:    pop bp
        mov [cs:ask], bx
        mov [cs:cb], di
        mov [cs:cb + 2], es
        inc word [cs:n_sw]
        iret

swap:   ; SI = from, DI = to, 64 KB
        push ds
        push es
        mov ds, si
        mov es, di
        xor si, si
        xor di, di
        mov cx, 0x4000
        cld
        rep movsd
        pop es
        pop ds
        ret

int72:  cli
        mov [cs:o_ss], ss
        mov [cs:o_sp], sp
        push cs
        pop ss
        mov sp, stk
        pushad
        push ds
        push es
        push cs
        pop ds
        mov ah, 0x51
        int 0x21
        lea ax, [bx + 0x10]
        mov [prog], ax
        mov si, ax
        mov di, [save]
        call swap
        mov es, [prog]
        xor di, di
        mov eax, 0x63636363
        mov cx, 0x4000
        rep stosd
        mov word [box], 1
        pushf
        call far [cs:old72]
        cli
        push cs
        pop ds
        mov word [box], 2
        mov si, [save]
        mov di, [prog]
        call swap
.more:  cmp word [ask], 0
        je .done
        mov word [ask], 0
        pushf
        call far [cs:cb]
        cli
        jmp .more
.done:  pop es
        pop ds
        popad
        mov ss, [cs:o_ss]
        mov sp, [cs:o_sp]
        iret
        times 512 db 0
stk:
resident:
install:
        mov ax, 0x352F
        int 0x21
        mov [old2f], bx
        mov [old2f + 2], es
        mov ax, 0x3572
        int 0x21
        mov [old72], bx
        mov [old72 + 2], es
        mov ax, cs
        add ax, (resident - $$ + 0x100 + 15) / 16
        mov [save], ax
        mov dx, int2f
        mov ax, 0x252F
        int 0x21
        mov dx, int72
        mov ax, 0x2572
        int 0x21
        mov dx, msg
        mov ah, 9
        int 0x21
        mov dx, (resident - $$ + 0x100 + 15) / 16 + 0x1000
        mov ax, 0x3100
        int 0x21
msg:    db "WINVM: DOS programs are in box 2, the packet IRQ comes in box 1", 13, 10, "$"
