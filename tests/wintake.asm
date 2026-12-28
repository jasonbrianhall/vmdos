; WINTAKE.COM: does what Windows 3.x does to take the CPU from the memory
; manager DOS runs under, and gives it back (VMXMS.SYS, src/hv.c hv_win_enter):
;
;   WINTAKE      386 Enhanced mode: INT 2Fh 1605h (DX=0), XMS allocated and
;                locked, the DS:SI routine with AX=0, protected mode with
;                paging of its own, the locked block by its physical address,
;                a V86 task's worth of BIOS calls from real mode, AX=1, 1606h
;   WINTAKE S    Standard mode: 1605h with DX=1 is real mode already
;   WINTAKE T    takes the CPU as Standard mode does and exits, leaving DOS in
;                the VM: JEMM386 LOAD, CWSDPMI programs and so on can run there
;   WINTAKE U    gives it back
;   WINTAKE A    Enhanced mode, but ends without giving the CPU back: DOS's
;                prompt has to be in V86 mode again all the same
;
; Prints a line per step and "ALL OK" or "FAILED: n". Run it twice: the
; second time goes the same way.
; Build: nasm -f bin -o WINTAKE.COM wintake.asm
        org 0x100
        cpu 386
KB      equ 6000                        ; the block: over 4 MB, so it crosses a page table

%macro say 1
        mov dx, %1
        call puts
%endmacro
%macro check 1                          ; ZF set: fine
        mov si, %1
        call result
%endmacro

start:  mov ax, cs                      ; stack in the segment, memory above it ours
        mov sp, stack_top
        mov byte [std], 0
        mov si, 0x81
.arg:   lodsb
        cmp al, 13
        je .go
        and al, 0xDF
        mov dx, 1
        mov di, 0x1605
        cmp al, 'T'
        je .only
        mov di, 0x1606
        cmp al, 'U'
        je .only
        cmp al, 'A'
        jne .notab
        mov byte [aband], 1
        jmp .go
.notab: cmp al, 'S'
        jne .arg
        mov byte [std], 1
        jmp .go
.only:  mov ax, di
        mov di, 0x030A
        xor cx, cx
        int 0x2F
        push cs
        pop ds
        smsw ax
        and al, 1
        add al, '0'
        mov [m_pe + 3], al
        mov dx, m_pe
        mov ah, 9
        int 0x21
        mov ax, 0x4C00
        int 0x21
.go:
        call smsw_pe                    ; under vmdos: V86 mode, PE set
        cmp al, 1
        check m_v86
        mov dx, emmname                 ; VMEMS.SYS there?
        call exists
        mov [had_emm], al

        ; a block from before Windows (SMARTDRV's, say), with something in it
        mov ax, 0x4310
        int 0x2F
        mov [xms], bx
        mov [xms+2], es
        push cs
        pop es
        mov dx, 64
        mov ah, 9
        call far [xms]
        mov [hold], dx
        cmp ax, 1
        check m_old
        mov eax, 0x0BADF00D
        call fill
        mov ax, [hold]
        call to_xms
        cmp ax, 1
        check m_oldw

        ; ---- Windows starts ----
        xor bx, bx
        mov es, bx
        mov ds, bx
        xor si, si
        xor cx, cx
        mov dl, [cs:std]
        xor dh, dh
        mov di, 0x030A
        mov ax, 0x1605
        int 0x2F
        push ds
        push cs
        pop ds
        pop word [cb+2]
        mov [cb], si
        push cs
        pop es
        or cx, cx
        check m_1605
        jnz near quit
        mov eax, [cb]
        cmp byte [std], 0
        jne .stdcb
        or eax, eax                     ; the routine is there
        setz al
        or al, al
        check m_cb
        jmp .hid
.stdcb: or eax, eax                     ; no routine in Standard mode
        check m_nocb
        call smsw_pe
        or al, al
        check m_real
.hid:   mov dx, emmname                 ; the EMS device is out of sight
        call exists
        or al, al
        check m_hidden

        ; ---- its memory ----
        mov ah, 8
        call far [xms]
        cmp ax, KB
        setb al
        or al, al
        check m_free
        mov dx, KB
        mov ah, 9
        call far [xms]
        mov [hnd], dx
        cmp ax, 1
        check m_alloc
        mov dx, [hnd]
        mov ah, 0x0C
        call far [xms]
        mov [phys], bx
        mov [phys+2], dx
        cmp ax, 1
        check m_lock
        mov dx, [hold]                  ; the old one too: it moves to where the address is real
        mov ah, 0x0C
        call far [xms]
        mov [phys2], bx
        mov [phys2+2], dx
        cmp ax, 1
        check m_lock2
        mov eax, 0x12345678             ; at 5000 KB into the block
        call fill
        mov ax, [hnd]
        mov dword [mv_doff], 5000*1024
        call to_xms
        cmp ax, 1
        check m_move

        ; ---- V86 mode off ----
        cmp byte [std], 0
        jne .inreal
        cli
        xor ax, ax
        mov cx, 0x1234                  ; registers must come through
        mov di, 0x5678
        mov bp, 0x9ABC
        call far [cb]
        setc al
        pushf
        pop bx
        sti
        or al, al
        check m_off
        test bx, 0x200                  ; interrupts still off
        check m_if
        mov ax, cx
        xor ax, 0x1234
        mov bx, di
        xor bx, 0x5678
        or ax, bx
        mov bx, bp
        xor bx, 0x9ABC
        or ax, bx
        check m_regs
        call smsw_pe
        or al, al
        check m_real
.inreal:
        call dosfile                    ; DOS and the disk, in real mode
        or al, al
        check m_file
        call tick                       ; the timer
        or al, al
        check m_tick

        ; ---- protected mode, paging, the blocks by address ----
        call protected
        mov eax, [seen]
        cmp eax, 0x12345678
        check m_pm1
        mov eax, [seen2]
        cmp eax, 0x0BADF00D
        check m_pm2
        mov ax, [hnd]                   ; what it wrote, through XMS again
        call from_xms
        mov eax, [buf]
        cmp eax, 0xCAFEBABE
        check m_pm3
        mov ax, 0x0E2E                  ; the screen's BIOS
        mov bx, 7
        int 0x10
        call dosfile
        or al, al
        check m_file2

        ; ---- and back ----
        cmp byte [aband], 0
        jne near quit
        cmp byte [std], 0
        jne .end
        cli
        mov ax, 1
        call far [cb]
        setc al
        sti
        or al, al
        check m_on
        call smsw_pe
        cmp al, 1
        check m_v86b
.end:   mov dx, [hnd]
        mov ah, 0x0D
        call far [xms]
        mov dx, [hnd]
        mov ah, 0x0A
        call far [xms]
        cmp ax, 1
        check m_freed
        mov dl, [std]
        xor dh, dh
        mov ax, 0x1606
        int 0x2F
        call smsw_pe
        cmp al, 1
        check m_v86b
        mov dx, emmname
        call exists
        cmp al, [had_emm]
        check m_emm
        mov dword [mv_doff], 0          ; the old block has what it had
        mov ax, [hold]
        call from_xms
        mov eax, [buf]
        cmp eax, 0x0BADF00D
        check m_kept
        mov dx, [hold]
        mov ah, 0x0D
        call far [xms]
        mov dx, [hold]
        mov ah, 0x0A
        call far [xms]
        cmp ax, 1
        check m_freed
        mov dx, 0x4000                  ; and XMS gives as much as before Windows
        mov ah, 9
        call far [xms]
        push dx
        cmp ax, 1
        check m_alloc
        pop dx
        mov ah, 0x0A
        call far [xms]
        mov ax, 0x1687                  ; vmdos's DPMI host answers again
        int 0x2F
        push cs
        pop es
        or ax, ax
        check m_dpmi
        call dosfile
        or al, al
        check m_file
        call tick
        or al, al
        check m_tick

quit:   cmp word [bad], 0
        jne .bad
        say m_allok
        mov ax, 0x4C00
        int 0x21
.bad:   say m_failed
        mov ax, [bad]
        add al, '0'
        mov dl, al
        mov ah, 2
        int 0x21
        say crlf
        mov ax, 0x4C01
        int 0x21

; ---- helpers ----
puts:   mov ah, 9
        int 0x21
        ret
result: pushf                           ; "ok  " or "BAD " and the $ string at SI
        jz .ok
        inc word [bad]
        mov dx, m_bad
        jmp .p
.ok:    mov dx, m_ok
.p:     call puts
        mov dx, si
        call puts
        mov dx, crlf
        call puts
        popf
        ret
smsw_pe:
        smsw ax
        and al, 1
        ret
exists: mov ax, 0x3D00                  ; DS:DX opens? AL=1
        int 0x21
        mov cl, 0
        jc .no
        mov bx, ax
        mov ah, 0x3E
        int 0x21
        mov cl, 1
.no:    mov al, cl
        ret
fill:   mov di, buf
        mov cx, 256
        cld
        rep stosd
        ret
to_xms: mov [mv_dh], ax                 ; 1 KB: buf -> handle AX at mv_doff
        mov word [mv_sh], 0
        push dword [mv_doff]
        pop dword [mv_do]
        mov word [mv_so], buf
        mov [mv_so+2], cs
        jmp xmove
from_xms:
        mov [mv_sh], ax
        mov word [mv_dh], 0
        push dword [mv_doff]
        pop dword [mv_so]
        mov word [mv_do], buf
        mov [mv_do+2], cs
xmove:  mov si, mv
        mov ah, 0x0B
        call far [xms]
        ret
tick:   push es                         ; 46Ch moves within about 2^25 loops: AL=0
        mov ax, 0x40
        mov es, ax
        mov eax, [es:0x6C]
        mov ecx, 0x2000000
.w:     cmp eax, [es:0x6C]
        jne .ok
        a32 loop .w
        mov al, 1
        pop es
        ret
.ok:    xor al, al
        pop es
        ret
dosfile:                                ; write, read back, compare, delete: AL=0
        mov eax, 0x600DF11E
        call fill
        mov dx, fname
        xor cx, cx
        mov ah, 0x3C
        int 0x21
        jc .bad
        mov bx, ax
        mov cx, 1024
        mov dx, buf
        mov ah, 0x40
        int 0x21
        jc .bad
        mov ah, 0x3E
        int 0x21
        xor eax, eax
        call fill
        mov dx, fname
        mov ax, 0x3D00
        int 0x21
        jc .bad
        mov bx, ax
        mov cx, 1024
        mov dx, buf
        mov ah, 0x3F
        int 0x21
        jc .bad
        mov ah, 0x3E
        int 0x21
        cmp dword [buf+1020], 0x600DF11E
        jne .bad
        mov dx, fname
        mov ah, 0x41
        int 0x21
        jc .bad
        xor al, al
        ret
.bad:   mov al, 1
        ret

; Protected mode with paging: linear 0-4 MB as it is, linear 4-8 MB the 4 MB
; from phys + 5000 KB on, 8-12 MB from phys2 on. In a V86 monitor none of
; this is allowed.
protected:
        mov ax, cs                      ; three tables and a directory above us, 4 KB aligned
        add ax, 0x1000 + 0xFF
        and ax, 0xFF00
        mov [pgseg], ax
        mov es, ax
        xor di, di
        xor eax, eax
        mov cx, 4096                    ; 16 KB
        cld
        rep stosd
        movzx ebx, word [pgseg]
        shl ebx, 4                      ; directory's physical address
        lea eax, [ebx + 0x1007]
        mov [es:0], eax
        add eax, 0x1000
        mov [es:4], eax
        add eax, 0x1000
        mov [es:8], eax
        mov eax, 7
        mov di, 0x1000
        call p_tab
        mov eax, [phys]
        add eax, 5000*1024
        or al, 7
        mov di, 0x2000
        mov cx, 16                      ; the block's last 1000 KB: 16 pages do
        call p_tabn
        mov eax, [phys2]
        or al, 7
        mov di, 0x3000
        mov cx, 16
        call p_tabn
        push cs
        pop es
        movzx eax, word [pgseg]
        shl eax, 4
        mov cr3, eax                    ; privileged, all of it
        xor eax, eax
        mov ax, cs
        shl eax, 4
        mov [gdt+8+2], ax
        ror eax, 16
        mov [gdt+8+4], al
        rol eax, 16
        add eax, gdt
        mov [gdtr+2], eax
        mov [p_rmcs], cs
        cli
        push ds
        push es
        lgdt [gdtr]
        mov eax, cr0
        or eax, 0x80000001
        mov cr0, eax
        jmp 0x08:p_pm
p_pm:    mov ax, 0x10                    ; flat data
        mov ds, ax
        mov eax, [dword 0x400000]
        mov edx, [dword 0x800000]
        mov dword [dword 0x400000], 0xCAFEBABE
        mov bx, 0x18                    ; 64 KB data, for real mode
        mov ds, bx
        mov ecx, cr0
        and ecx, 0x7FFFFFFE
        mov cr0, ecx
        db 0xEA
        dw p_rm
p_rmcs:   dw 0                            ; (filled in below)
p_rm:    pop es
        pop ds
        mov [seen], eax
        mov [seen2], edx
        sti
        ret
p_tab:   mov cx, 1024
p_tabn:  stosd
        add eax, 4096
        loop p_tabn
        ret

gdtr:   dw 31
        dd 0
        align 8
gdt:    dq 0
        dw 0xFFFF, 0, 0x9A00, 0         ; 08h: this segment's code
        dw 0xFFFF, 0, 0x9200, 0x00CF    ; 10h: flat
        dw 0xFFFF, 0, 0x9200, 0         ; 18h: 64 KB

std:    db 0
aband:  db 0
had_emm: db 0
bad:    dw 0
xms:    dd 0
cb:     dd 0
hold:   dw 0
hnd:    dw 0
phys:   dd 0
phys2:  dd 0
seen:   dd 0
seen2:  dd 0
pgseg:  dw 0
mv_doff: dd 0
mv:     dd 1024
mv_sh:  dw 0
mv_so:  dd 0
mv_dh:  dw 0
mv_do:  dd 0
emmname: db "EMMXXXX0", 0
fname:  db "WINTAKE.TMP", 0
crlf:   db 13, 10, "$"
m_pe:   db "PE=0", 13, 10, "$"
m_ok:   db "ok   $"
m_bad:  db "BAD  $"
m_v86:  db "V86 mode to begin with$"
m_old:  db "XMS block from before$"
m_oldw: db "  written$"
m_1605: db "1605h: nobody minds$"
m_cb:   db "  the DS:SI routine$"
m_nocb: db "  no DS:SI routine (Standard mode)$"
m_hidden: db "EMMXXXX0 out of sight$"
m_free: db "XMS: enough free$"
m_alloc: db "XMS: allocate$"
m_lock: db "XMS: lock$"
m_lock2: db "XMS: lock the old block$"
m_move: db "XMS: move$"
m_off:  db "AX=0: V86 mode off$"
m_if:   db "  interrupts still off$"
m_regs: db "  registers kept$"
m_real: db "  real mode$"
m_file: db "DOS file, written and read$"
m_tick: db "timer ticks$"
m_pm1:  db "protected mode, paging: block at its physical address$"
m_pm2:  db "  the old block too$"
m_pm3:  db "  its write, seen through XMS$"
m_file2: db "DOS file after protected mode$"
m_on:   db "AX=1: V86 mode on$"
m_v86b: db "  V86 mode$"
m_freed: db "XMS: free$"
m_emm:  db "EMMXXXX0 back$"
m_kept: db "the old block's contents$"
m_dpmi: db "vmdos's DPMI host$"
m_allok: db "ALL OK", 13, 10, "$"
m_failed: db "FAILED: $"
        align 4
buf     equ $
stack_top equ $ + 1024 + 2048
