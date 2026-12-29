; SBHIGH.COM: Windows 3.x's sound driver has its DMA buffer above 1 MB. Plays
; a tone of 8000 samples (about 0.7 s) from 4A0000h and waits for the card's interrupt,
; as Windows waits for its last sound before it exits. In VMHV's VM (WINTAKE
; T), or it isn't there. SBHIGH F0: from F00000h; SBHIGH L: 80000h.
; Build: nasm -f bin -o SBHIGH.COM sbhigh.asm
        org 0x100
        cpu 386
BASE    equ 0x220
LEN     equ 8000
        mov byte [page_], 0x4A
        cmp byte [0x82], 'F'
        jne .p
        mov byte [page_], 0xF0
.p:     cmp byte [0x82], 'L'
        jne .r
        mov byte [page_], 8
.r:     mov di, tone                    ; a square wave, about 690 Hz, copied there
        mov cx, LEN
        xor bx, bx
.t:     mov al, 0x50
        test bl, 8
        jz .t2
        mov al, 0xB0
.t2:    stosb
        inc bx
        loop .t
        cmp byte [page_], 8
        jne .hi
        push es
        push 0x8000
        pop es
        xor di, di
        mov si, tone
        mov cx, LEN
        rep movsb
        pop es
        jmp .c
.hi:    smsw ax                         ; real mode: FS gets a 4 GB limit
        test al, 1
        jz .rm
        mov dx, notvm
        mov ah, 9
        int 0x21
        ret
.rm:    in al, 0x92                     ; A20
        or al, 2
        out 0x92, al
        xor eax, eax
        mov ax, ds
        shl eax, 4
        add eax, gdt
        mov [gdtr + 2], eax
        cli
        push fs
        lgdt [gdtr]
        mov eax, cr0
        or al, 1
        mov cr0, eax
        mov dx, 8
        mov fs, dx
        and al, 0xFE
        mov cr0, eax
        xor dx, dx
        mov fs, dx
        movzx edi, byte [page_]
        shl edi, 16
        mov si, tone
        mov cx, LEN
.cp:    lodsb
        mov [fs:edi], al
        inc edi
        loop .cp
        pop fs
        sti
.c:     mov dx, BASE + 6                ; reset the DSP
        mov al, 1
        out dx, al
        mov cx, 1000
.w:     in al, 0x80
        loop .w
        xor al, al
        out dx, al
        mov cx, 1000
.w2:    in al, 0x80
        loop .w2
        mov al, 5                       ; channel 1: masked, mode, address, page, count
        out 0x0A, al
        out 0x0C, al
        mov al, 0x49
        out 0x0B, al
        xor al, al
        out 2, al
        out 2, al
        mov al, [page_]
        out 0x83, al
        mov al, (LEN - 1) & 0xFF
        out 3, al
        mov al, (LEN - 1) >> 8
        out 3, al
        mov al, 1
        out 0x0A, al
        push es                         ; IRQ 5's handler
        mov ax, 0x350D
        int 0x21
        mov [old], bx
        mov [old + 2], es
        pop es
        mov dx, irq
        mov ax, 0x250D
        int 0x21
        in al, 0x21
        mov [mask_], al
        and al, 0xDF
        out 0x21, al
        mov bl, 0xD1                    ; speaker on
        call dsp
        mov bl, 0x40                    ; 11 kHz
        call dsp
        mov bl, 165
        call dsp
        mov bl, 0x14                    ; 8-bit, once
        call dsp
        mov bl, (LEN - 1) & 0xFF
        call dsp
        mov bl, (LEN - 1) >> 8
        call dsp
        push es
        push 0x40
        pop es
        mov bx, [es:0x6C]
.wait:  hlt
        cmp byte [got], 0
        jnz .done
        mov ax, [es:0x6C]
        sub ax, bx
        cmp ax, 91
        jb .wait
        pop es
        mov dx, bad
        jmp .say
.done:  mov ax, [es:0x6C]
        sub ax, bx
        pop es
        add al, '0'                     ; ticks: about 13
        mov [n], al
        cmp al, '9'
        jbe .d
        mov byte [n - 1], '1'
        sub byte [n], 10
.d:     mov dx, ok
.say:   mov ah, 9
        int 0x21
        mov al, [mask_]
        out 0x21, al
        lds dx, [old]
        mov ax, 0x250D
        int 0x21
        ret
irq:    push ax
        push dx
        mov byte [cs:got], 1
        mov dx, BASE + 0xE              ; acknowledged
        in al, dx
        mov al, 0x20
        out 0x20, al
        pop dx
        pop ax
        iret
old     dd 0
mask_   db 0
got     db 0
dsp:    mov dx, BASE + 0xC
.b:     in al, dx
        test al, 0x80
        jnz .b
        mov al, bl
        out dx, al
        ret
page_   db 0
bad:    db "SBHIGH BAD: the sound never ended", 13, 10, "$"
ok:     db "SBHIGH OK: the sound ended after 0"
n:      db "0 ticks", 13, 10, "$"
notvm:  db "SBHIGH: WINTAKE T first", 13, 10, "$"
        align 8
gdt:    dq 0, 0x00CF92000000FFFF
gdtr:   dw 15
        dd 0
tone:
