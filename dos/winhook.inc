; winhook: what Windows 3.x says to a memory manager when it starts and ends
; (INT 2Fh AX=1605h/1606h), passed on to vmdos (AX=5659h: v86.c win_api).
; For VMXMS.SYS (FreeDOS) and vmdos's BIOS (shell=kernel: src/bios.asm). The
; includer's INT 2Fh handler jumps to win_start or win_end, with the next
; handler in win_old2f and the BIOS's INT 2Fh stub in stub2f.
; Windows starts. The others in the chain first; CX not 0: somebody said no.
win_start:
        pushf
        call far [cs:win_old2f]
        jcxz .ok
        iret
.ok:    push ax
        push di
        push bx
        push es
        push cs
        pop es
        mov di, why                     ; can it have the CPU?
        mov cx, why_len
        xor bx, bx
        call vmdos
        xor cx, cx
        cmp bx, 0x564D                  ; no answer: an older vmdos
        jne .no
        cmp ax, 0xFF                    ; VMHV's VM: the CPU is Windows' to take as it is
        je .out
        or ax, ax
        jnz .no
        test dl, 1
        jnz .std
        mov ax, ds                      ; 386 Enhanced mode: it calls win_cpu when it's ready.
        or ax, si                       ; Only one can offer that
        jnz .no
        push cs
        pop ds
        mov si, win_cpu
        jmp .out
.std:   mov bx, 4                       ; Standard mode: real mode from here on
        call vmdos
.out:   pop es
        pop bx
        pop di
        pop ax
        iret
.no:    push ds                         ; Windows itself says nothing
        push dx
        push cs
        pop ds
        mov dx, why
        mov ah, 9
        int 0x21
        pop dx
        pop ds
        mov cx, 1
        jmp .out

; Windows has ended (or didn't start after all).
win_end:
        pushf
        call far [cs:win_old2f]
        push ax
        push bx
        mov bx, 2                       ; back to V86 mode, if it isn't yet (Standard mode)
        call vmdos
        mov bx, 3
        call vmdos
        pop bx
        pop ax
        iret

; Windows calls this, interrupts off: AX=0 real mode, AX=1 V86 mode. Carry: can't.
win_cpu:
        push ax
        push bx
        cmp ax, 1
        ja .bad
        mov bx, ax
        inc bx                          ; 1: into the VM, 2: out of it
        call vmdos
        or ax, ax
        jnz .bad
        pop bx
        pop ax
        clc
        retf
.bad:   pop bx
        pop ax
        stc
        retf

; vmdos's BIOS, directly: DOS ends the INT 2Fh chain before it (vmapi.inc).
vmdos:  mov ax, 0x5659
        pushf
        cli
        call far [cs:stub2f]
        ret

why:    db "vmdos: Windows can't start here.", 13, 10, "$"
        times 100 - ($ - why) db 0
why_len equ $ - why
