; WINVM.COM: packet drivers and Windows 3.x's DOS boxes, without Windows.
; Resident, it is what a TSR loaded before Windows sees: programs run in "box
; 2" (INT 2Fh AX=1683h), but the packet IRQ, and every other timer tick, comes
; in "box 1", where the program isn't: its first 64 KB are 63h bytes
; meanwhile, and its interrupt vectors aren't set. AX=1685h, "switch to that box and call me", is done once the
; IRQ's handler has returned.
; VMPKT, WINVM, then PING host: the answers have to come. VMPKT, VMIPX, WINVM,
; then IPXTEST on two PCs: hellos, replies, ESRs, AES 1. WINVM N: the box is
; closed, with whatever its programs left behind, and programs run in a new one.
; Build: nasm -f bin -o WINVM.COM winvm.asm
        org 0x100
        cpu 386
        jmp install
box     dw 2
mine    dw 2                            ; the box programs run in
n_ask   dw 0                            ; calls to make in box 2
cbs     times 8 dd 0
old2f   dd 0
old72   dd 0
old8    dd 0
h_ptr   dd 0
tick    db 0
busy    db 0
save    dw 0                            ; segment of 64 KB
prog    dw 0
o_ss    dw 0
o_sp    dw 0

int2f:  cmp ax, 0x1683
        je .id
        cmp ax, 0x1685
        je .call
        cmp ax, 0x1681
        je .crit
        cmp ax, 0x1682
        je .crit
        cmp ax, 0x16FE
        je .new
        jmp far [cs:old2f]
.new:   inc word [cs:mine]              ; WINVM N: that box is closed, here's another
        inc word [cs:box]
        iret
.id:    mov bx, [cs:box]
.crit:  iret
.call:  push bp
        mov bp, sp
        and byte [bp + 6], 0xFE
        cmp bx, [cs:mine]
        je .ok
        or byte [bp + 6], 1             ; no such box
        pop bp
        mov ax, 1
        iret
.ok:    pop bp
        push bx
        mov bx, [cs:n_ask]
        cmp bx, 8
        jae .full
        inc word [cs:n_ask]
        shl bx, 2
        mov [cs:cbs + bx], di
        mov [cs:cbs + bx + 2], es
.full:  pop bx
        iret

ivt:    ; trade the interrupt table with vecs, the other box's
        push ds
        push es
        push cs
        pop ds
        xor di, di
        mov es, di
        mov si, vecs
        mov cx, 256
.l:     mov eax, [si]
        xchg eax, [es:di]
        mov [si], eax
        add si, 4
        add di, 4
        loop .l
        pop es
        pop ds
        ret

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

int8:   xor byte [cs:tick], 1
        jz .own
        cmp byte [cs:busy], 0
        jne .own
        push dword [cs:old8]
        jmp other
.own:   jmp far [cs:old8]
int72:  push dword [cs:old72]

; the handler on the stack, in box 1
other:  cli
        push ax
        push bx
        mov ah, 0x51                    ; the shell's: that starts below us
        int 0x21
        mov ax, cs
        cmp ax, bx
        pop bx
        pop ax
        jb .prog
        retf                            ; (its flags are there: as from the interrupt)
.prog:  pop dword [cs:h_ptr]
        mov byte [cs:busy], 1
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
        call ivt
        mov word [box], 1
        pushf
        call far [cs:h_ptr]
        cli
        push cs
        pop ds
        call ivt
        mov ax, [mine]
        mov [box], ax
        mov si, [save]
        mov di, [prog]
        call swap
.more:  cmp word [n_ask], 0
        je .done
        mov eax, [cbs]                  ; the first
        mov [h_ptr], eax
        dec word [n_ask]
        mov si, cbs + 4
        mov di, cbs
        push cs
        pop es
        cld
        mov cx, 7
        rep movsd
        pushf
        call far [cs:h_ptr]
        cli
        jmp .more
.done:  mov byte [busy], 0
        pop es
        pop ds
        popad
        mov ss, [cs:o_ss]
        mov sp, [cs:o_sp]
        iret
        times 512 db 0
stk:
vecs:   times 256 dd 0
resident:
install:
        cmp byte [0x82], 'N'
        jne .inst
        mov ax, 0x16FE
        int 0x2F
        ret
.inst:
        mov ax, 0x352F
        int 0x21
        mov [old2f], bx
        mov [old2f + 2], es
        mov ax, 0x3572
        int 0x21
        mov [old72], bx
        mov [old72 + 2], es
        mov ax, 0x3508
        int 0x21
        mov [old8], bx
        mov [old8 + 2], es
        mov ax, cs
        add ax, (resident - $$ + 0x100 + 15) / 16
        mov [save], ax
        mov dx, int2f
        mov ax, 0x252F
        int 0x21
        mov dx, int72
        mov ax, 0x2572
        int 0x21
        mov dx, int8
        mov ax, 0x2508
        int 0x21
        push ds
        push cs
        pop es
        xor si, si
        mov ds, si
        mov di, vecs
        mov cx, 512
        cld
        rep movsw
        pop ds
        mov dx, msg
        mov ah, 9
        int 0x21
        mov dx, (resident - $$ + 0x100 + 15) / 16 + 0x1000
        mov ax, 0x3100
        int 0x21
msg:    db "WINVM: DOS programs are in box 2, the packet IRQ comes in box 1", 13, 10, "$"
