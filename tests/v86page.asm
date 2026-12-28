; V86PAGE.COM: DOS under a small V86 monitor that leaves pages unmapped, as
; Windows 3.x does in its DOS sessions: the text screen (B8000h) and a file
; buffer, mapped on their first touch (#PF). DOS and the BIOS live in vmdos,
; not in the guest, so vmdos has to raise those faults for them
; (src/hv.c, kdos_buffer_fault, screen_fault). In VMHV, or after WINTAKE T.
;   V86PAGE      prints the page faults seen and whether the data came through
; Build: nasm -f bin -o V86PAGE.COM v86page.asm
        org 0x100
        cpu 486
BUF     equ 0x7000                      ; the file buffer's segment (2 pages)
        smsw ax
        test al, 1
        mov dx, m_v86
        jnz near say
        ; a file of 8 KB to read back
        mov ax, BUF
        mov es, ax
        xor di, di
        mov eax, 0x5A5A1234
        mov cx, 2048
        cld
        rep stosd
        mov dx, fname
        xor cx, cx
        mov ah, 0x3C
        int 0x21
        jc near bad
        mov bx, ax
        push ds
        mov ax, BUF
        mov ds, ax
        xor dx, dx
        mov cx, 8192
        mov ah, 0x40
        int 0x21
        pop ds
        mov ah, 0x3E
        int 0x21
        mov ax, BUF
        mov es, ax
        xor di, di
        xor eax, eax
        mov cx, 2048
        rep stosd
        ; graphics with the planes at B800h, then text again, below
        ; ---- tables ----
        mov ax, cs
        add ax, 0x1000 + 0xFF
        and ax, 0xFF00
        mov [pgseg], ax
        mov es, ax
        xor di, di
        xor eax, eax
        mov cx, 2048
        rep stosd
        movzx ebx, word [pgseg]
        shl ebx, 4
        mov [pdir], ebx
        lea eax, [ebx + 0x1007]
        mov [es:0], eax
        mov eax, 7
        mov di, 0x1000
        mov cx, 1024
.pt:    stosd
        add eax, 4096
        loop .pt
        mov di, 0x1000 + 0xB8 * 4       ; B8000h-BFFFFh not there
        xor eax, eax
        mov cx, 8
        rep stosd
        mov di, 0x1000 + (BUF >> 8) * 4
        mov cx, 2
        rep stosd
        push cs
        pop es
        xor eax, eax
        mov ax, cs
        shl eax, 4
        mov [base], eax
        mov ebx, eax
        mov [gdt + 0x08 + 2], ax
        mov [gdt + 0x10 + 2], ax
        mov [gdt + 0x28 + 2], ax
        shr eax, 16
        mov [gdt + 0x28 + 4], al
        mov [gdt + 0x08 + 4], al
        mov [gdt + 0x10 + 4], al
        lea eax, [ebx + tss]
        mov [gdt + 0x20 + 2], ax
        shr eax, 16
        mov [gdt + 0x20 + 4], al
        lea eax, [ebx + gdt]
        mov [gdtr + 2], eax
        lea eax, [ebx + idt]
        mov [idtr + 2], eax
        push cs                         ; the TSS and its bitmap: zeros
        pop es
        mov di, idt
        xor ax, ax
        mov cx, (stk0 - idt) / 2
        rep stosw
        mov word [tss + 102], 104       ; I/O bitmap: 8 KB of 0, every port allowed
        mov dword [tss + 4], stk0
        mov word [tss + 8], 0x10
        mov di, idt                     ; 256 gates, 10-byte stubs
        mov ax, stubs
        mov cx, 256
.gate:  mov [di], ax
        mov word [di + 2], 8
        mov word [di + 4], 0xEE00
        mov word [di + 6], 0
        add di, 8
        add ax, 10
        loop .gate
        mov word [idt + 14 * 8], pf
        mov [rmss], ss
        mov [rmsp], sp
        mov [rmcs], cs
        cli
        lgdt [gdtr]
        lidt [idtr]
        mov eax, [pdir]
        mov cr3, eax
        mov eax, cr0
        or eax, 0x80000001
        mov cr0, eax
        jmp dword 8:pm
        bits 32
pm:     mov ax, 0x10
        mov ds, ax
        mov ss, ax
        mov esp, stk0
        push dword 2                    ; NT off, or IRETD goes for a task
        popfd
        mov ax, 0x20
        ltr ax
        movzx eax, word [rmcs]
        push eax                        ; GS FS DS ES
        push eax
        push eax
        push eax
        push eax                        ; SS ESP
        push dword v86sp
        push dword 0x23202              ; VM, IOPL 3, IF
        push eax
        push dword v86
        iretd
pf:     push eax                        ; the page is there from now on
        push ebx
        push ds
        push es
        mov ax, 0x10
        mov ds, ax
        mov ax, 0x18
        mov es, ax
        mov eax, cr2
        and eax, 0xFFFFF000
        cmp eax, 0xB8000
        jb .buf
        inc word [n_scr]
        jmp .map
.buf:   inc word [n_buf]
.map:   mov ebx, eax
        shr ebx, 10
        add ebx, [pdir]
        or al, 7
        mov [es:ebx + 0x1000], eax
        mov eax, cr3
        mov cr3, eax
        pop es
        pop ds
        pop ebx
        pop eax
        add esp, 4
        iretd
stubs:
%assign v 0
%rep 256
        db 0x68
        dd v
        db 0xE9
        dd refl - $ - 4
%assign v v+1
%endrep
refl:   pushad                          ; +32 vector, +36 EIP CS EFLAGS ESP SS
        mov ax, 0x18
        mov ds, ax
        mov eax, [ss:esp + 32]
        cmp al, 0xFE
        je leave_
        cmp al, 13
        je dead
        cmp al, 6
        je dead
        lea ebp, [esp + 36]
        test dword [ss:ebp + 8], 0x20000        ; EFLAGS where they belong?
        jnz .noerr
        add ebp, 4                      ; no: an error code came along
.noerr: movzx ebx, word [ss:ebp + 16]   ; the interrupt, to the V86 stack and the IVT's handler
        shl ebx, 4
        sub word [ss:ebp + 12], 6
        movzx ecx, word [ss:ebp + 12]
        add ebx, ecx
        mov ecx, [ss:ebp + 0]
        mov [ebx], cx
        mov ecx, [ss:ebp + 4]
        mov [ebx + 2], cx
        mov ecx, [ss:ebp + 8]
        mov [ebx + 4], cx
        and dword [ss:ebp + 8], ~0x200
        movzx ecx, word [eax * 4]
        mov [ss:ebp + 0], ecx
        movzx ecx, word [eax * 4 + 2]
        mov [ss:ebp + 4], ecx
        mov [ss:newsp], ebp
        popad
        mov esp, [ss:newsp]
        iretd
dead:   hlt
        jmp dead
leave_: cli
        mov eax, cr0
        and eax, 0x7FFFFFFF
        mov cr0, eax
        jmp 0x28:pm16
        bits 16
pm16:   mov ax, 0x30
        mov ds, ax
        mov es, ax
        mov fs, ax
        mov gs, ax
        mov ss, ax
        mov eax, cr0
        and al, 0xFE
        mov cr0, eax
        db 0xEA
        dw rm
rmcs:   dw 0
rm:     mov ax, cs
        mov ds, ax
        mov es, ax
        mov ss, [rmss]
        mov sp, [rmsp]
        lidt [rmidt]
        sti
        mov dx, m_scr
        mov ah, 9
        int 0x21
        mov ax, [n_scr]
        call num
        mov dx, m_buf
        mov ah, 9
        int 0x21
        mov ax, [n_buf]
        call num
        mov dx, fname
        mov ah, 0x41
        int 0x21
        cmp byte [good], 1
        jne bad
        cmp word [n_scr], 0
        je bad
        cmp word [n_buf], 2
        jne bad
        mov dx, m_ok
say:    mov ah, 9
        int 0x21
        ret
bad:    mov dx, m_bad
        jmp say
num:    add al, '0'
        mov dl, al
        mov ah, 2
        int 0x21
        ret
; ---- in V86 mode ----
v86:    mov dx, m_hello                 ; DOS writes to the screen (first touch)
        mov ah, 9
        int 0x21
        mov dx, fname                   ; and reads into pages that aren't there
        mov ax, 0x3D00
        int 0x21
        jc .out
        mov bx, ax
        push ds
        mov ax, BUF
        mov ds, ax
        xor dx, dx
        mov cx, 8192
        mov ah, 0x3F
        int 0x21
        pop ds
        mov ah, 0x3E
        int 0x21
        mov ax, BUF
        mov es, ax
        xor di, di
        mov eax, 0x5A5A1234
        mov cx, 2048
        cld
        repe scasd
        jne .modes
        mov byte [good], 1
.modes: cmp byte [0x82], 'M'            ; V86PAGE M: the planes at B800h, then text mode
        jne .out
        mov ax, 0x12
        int 0x10
        mov dx, 0x3CE
        mov ax, 0x0D06
        out dx, ax
        mov ax, 3
        int 0x10
        mov dx, m_hello
        mov ah, 9
        int 0x21
.out:   int 0xFE

        align 8
gdt:    dq 0
        dw 0xFFFF, 0, 0x9A00, 0x0040    ; 08h code 32
        dw 0xFFFF, 0, 0x9200, 0x0040    ; 10h data, this segment
        dw 0xFFFF, 0, 0x9200, 0x00CF    ; 18h flat
        dw 104 + 8192, 0, 0x8900, 0     ; 20h TSS
gdt28:  dw 0xFFFF, 0, 0x9A00, 0         ; 28h code 16 (base below)
        dw 0xFFFF, 0, 0x9200, 0         ; 30h data 16
gdtr:   dw 0x37
        dd 0
idtr:   dw 0x7FF
        dd 0
rmidt:  dw 0x3FF
        dd 0
base:   dd 0
newsp:  dd 0
pdir:   dd 0
pgseg:  dw 0
rmss:   dw 0
rmsp:   dw 0
n_scr:  dw 0
n_buf:  dw 0
good:   db 0
fname:  db "V86PAGE.TMP", 0
m_hello: db "text from DOS in V86 mode", 13, 10, "$"
m_scr:  db "page faults: screen $"
m_buf:  db ", file buffer $"
m_ok:   db 13, 10, "V86PAGE OK", 13, 10, "$"
m_bad:  db 13, 10, "V86PAGE BAD", 13, 10, "$"
m_v86:  db "V86 mode: run it in VMHV or after WINTAKE T", 13, 10, "$"
        align 16
idt     equ $
tss     equ idt + 2048
stk0    equ tss + 104 + 8192 + 8 + 1024
v86sp   equ stk0 + 2048
