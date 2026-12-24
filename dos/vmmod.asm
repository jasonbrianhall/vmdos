; VMMOD.COM: loadable kernel modules (.VMD) for vmdos (src/module.cpp).
;   VMMOD                      the modules loaded, and the firmware given them
;   VMMOD LOAD name            load C:\LIB\MODULES\name.VMD, or from a folder
;                              under it (NIC, WIFI, VIDEO, ...: whatever is there) (or the file
;                              named, with a path or an extension), with the
;                              firmware it lists from C:\LIB\FIRMWARE\..., and
;                              start it: its cards join VMNIC's list
;   VMMOD name                 what the module says of itself (its card)
;   VMMOD name args            a command for it, e.g.
;                                VMMOD ath9k scan
;                                VMMOD ath9k ssid=MyNetwork
;                                VMMOD ath9k key=my passphrase
; (INT 2Fh AX=564Fh; dos/vmapi.inc.)
        cpu 386
        org 100h

CHUNK   equ 16384

start:  mov sp, stack_top
        mov byte [tries], 0             ; (.bss isn't zeroed by DOS)
        mov si, 81h
        call skipsp
        cmp byte [si], 13
        je list
        ; LOAD?
        mov di, kw_load
        call keyword
        jc .ctl
        call skipsp
        cmp byte [si], 13
        je usage
        jmp load
.ctl:   jmp control

; ---------------------------------------------------------------- list
list:   mov ax, 564Fh
        mov bl, 6
        push cs
        pop es
        mov di, buf
        mov cx, CHUNK
        call vmapi
        cmp bx, 564Dh
        jne novm
        or ax, ax
        jnz .have
        mov si, msg_none
        call putz
        jmp exit0
.have:  mov si, buf
        call putz
        jmp exit0

; ---------------------------------------------------------------- control
; "name [args]": BL=8 (status) without args, BL=9 with
control:
        mov di, line                    ; copy the tail, CR -> NUL
.cp:    lodsb
        cmp al, 13
        je .end
        stosb
        jmp .cp
.end:   dec di                          ; trailing blanks off
        cmp di, line
        jb .z
        cmp byte [di], ' '
        je .end
.z:     inc di
        mov byte [di], 0
        mov bl, 8                       ; a blank in it: a command
        mov si, line
.sp:    lodsb
        or al, al
        jz .go
        cmp al, ' '
        jne .sp
        mov bl, 9
.go:    mov ax, 564Fh
        mov si, line
        push cs
        pop es
        mov di, buf
        mov cx, CHUNK
        call vmapi
        cmp bx, 564Dh
        jne novm
        cmp ax, 10                      ; not done yet (a scan): wait, ask again
        je .wait
        cmp ax, 8
        jne .ok
        mov si, msg_nomod
        call putz
        jmp exit1
.ok:    push ax
        cmp byte [tries], 0             ; after the dots: a new line
        je .ok2
        mov si, crlf
        call putz
.ok2:   mov si, buf
        call putz
        cmp byte [buf], 0
        je .nl
        mov si, crlf
        call putz
.nl:    pop ax
        or ax, ax
        jz exit0
        mov si, msg_ctlerr
        call putz
        jmp exit1
.wait:  mov si, buf                     ; what it said (once: "Scanning")
        call putz
        inc byte [tries]
        cmp byte [tries], 40            ; about 20 s
        ja .gaveup
        mov si, dot
        call putz
        call halfsec
        mov bl, 9
        jmp .go
.gaveup:mov si, msg_gaveup
        call putz
        jmp exit1

; wait about half a second (9 BIOS ticks), letting the kernel's tick run
halfsec:
        push ds
        xor ax, ax
        mov ds, ax
        mov ax, [46Ch]
.hw:    sti
        mov dx, [46Ch]
        sub dx, ax
        cmp dx, 9
        jb .hw
        pop ds
        ret

; ---------------------------------------------------------------- load
load:   ; the file: as given if it has a '\', ':' or '.', else C:\LIB\MODULES\name.VMD
        ; or C:\LIB\MODULES\<folder>\name.VMD
        mov di, path
        mov bx, si                      ; does the name have a path or an extension?
        xor dl, dl
.scan:  mov al, [bx]
        cmp al, 13
        je .sd
        cmp al, ' '
        je .sd
        cmp al, '\'
        je .has
        cmp al, ':'
        je .has
        cmp al, '.'
        je .has
        inc bx
        jmp .scan
.has:   mov dl, 1
        inc bx
        jmp .scan
.sd:    or dl, dl
        jnz .copy
        push si
        mov si, moddir
        call strcpy
        pop si
.copy:  lodsb
        cmp al, 13
        je .cd
        cmp al, ' '
        je .cd
        stosb
        jmp .copy
.cd:    or dl, dl
        jnz .z
        push si
        mov si, modext
        call strcpy
        pop si
.z:     mov byte [di], 0
        mov [given], dl

        cmp byte [given], 0
        jne .open
        call in_folders                 ; a bare name: the folders under C:\LIB\MODULES first
        jnc .op                         ; (an older install's copy at the top won't shadow them)
.open:  mov dx, path                    ; then the name as given / C:\LIB\MODULES\name.VMD
        call fopen
        jnc .op
.nof:   mov si, msg_nofile
        call putz
        jmp exit1
.op:    mov [fh], ax
        mov si, msg_loading
        call putz
        mov si, path
        call putz
        mov si, crlf
        call putz
        call fsize                      ; DX:AX
        mov cx, ax
        mov ax, 564Fh
        mov bl, 0
        call vmapi
        cmp bx, 564Dh
        jne novm
        or ax, ax
        jnz err
        mov bl, 1                       ; the pieces
        call push_file
        jc err
        ; link
        mov ax, 564Fh
        mov bl, 2
        push cs
        pop es
        mov di, fwlist
        call vmapi
        or ax, ax
        jnz err

        ; its firmware
        mov si, fwlist
.fw:    cmp byte [si], 0
        je .start
        mov [fwname], si
        mov di, path
        push si
        mov si, fwdir
        call strcpy
        pop si
.fc:    lodsb                           ; '/' -> '\'
        cmp al, '/'
        jne .fs
        mov al, '\'
.fs:    stosb
        or al, al
        jnz .fc
        push si
        mov dx, path
        call fopen
        jc .fwmiss
        mov [fh], ax
        call fsize
        mov cx, ax
        mov si, [fwname]
        mov ax, 564Fh
        mov bl, 3
        call vmapi
        or ax, ax
        jnz .fwerr
        mov bl, 4
        call push_file
        jc .fwerr
        mov si, msg_fw
        call putz
        mov si, path
        call putz
        mov si, crlf
        call putz
        pop si
        jmp .fw
.fwerr: mov bx, [fh]
        mov ah, 3Eh
        int 21h
.fwmiss:pop si
        jmp .fw                         ; (the module says if it needed it)

.start: mov ax, 564Fh
        mov bl, 5
        call vmapi
        or ax, ax
        jnz err
        or cx, cx
        jz .own
.cards: mov si, msg_started
        call putz
        mov ax, cx
        call putdec
        mov si, msg_cards
        call putz
        jmp exit0
        ; no network card: a module that drives something else (HSWHDMI:
        ; a graphics port) says what it did through its own status
.own:   mov si, path                    ; its name: the file's base name
        mov bx, si
.bn:    lodsb
        or al, al
        jz .bnd
        cmp al, '\'
        je .bs
        cmp al, ':'
        jne .bn
.bs:    mov bx, si
        jmp .bn
.bnd:   mov si, bx
        mov di, line
.bc:    lodsb
        cmp al, '.'
        je .bz
        stosb
        or al, al
        jnz .bc
        dec di
.bz:    mov byte [di], 0
        mov ax, 564Fh
        mov bl, 8
        mov si, line
        push cs
        pop es
        mov di, buf
        mov cx, CHUNK
        call vmapi
        or ax, ax
        jnz .none                       ; no status of its own
        mov si, buf
        call putz
        mov si, crlf
        call putz
        jmp exit0
.none:  mov si, msg_started
        call putz
        mov si, line
        call putz
        mov si, msg_nocard
        call putz
        jmp exit0

; the open file [fh] to the kernel, in pieces, with call BL; CF on error (AX)
push_file:
        mov [pbl], bl
.rd:    mov ah, 3Fh
        mov bx, [fh]
        mov cx, CHUNK
        mov dx, buf
        int 21h
        jc .ioerr
        or ax, ax
        jz .done
        mov cx, ax
        mov si, buf
        mov ax, 564Fh
        mov bl, [pbl]
        call vmapi
        or ax, ax
        jnz .kerr
        jmp .rd
.done:  mov bx, [fh]
        mov ah, 3Eh
        int 21h
        clc
        ret
.ioerr: mov ax, 7
.kerr:  push ax
        mov bx, [fh]
        mov ah, 3Eh
        int 21h
        pop ax
        stc
        ret

; Each folder under C:\LIB\MODULES (NIC, WIFI, VIDEO, ...):
; C:\LIB\MODULES\<folder>\name.VMD. Opened: AX the handle, path the file.
; CF if no folder has it, path back to C:\LIB\MODULES\name.VMD.
in_folders:
        mov si, path + moddir_len       ; name.VMD
        mov di, fname
        call strcpy
        mov byte [di], 0
        mov ah, 1Ah                     ; find's results go to dta
        mov dx, dta
        int 21h
        mov ah, 4Eh
        mov cx, 10h                     ; folders too
        mov dx, dirpat
        int 21h
.next:  jc .none
        test byte [dta + 15h], 10h      ; a folder
        jz .skip
        cmp byte [dta + 1Eh], '.'       ; not . or ..
        je .skip
        mov di, path
        mov si, moddir
        call strcpy
        mov si, dta + 1Eh
        call strcpy
        mov al, '\'
        stosb
        mov si, fname
        call strcpy
        mov byte [di], 0
        mov dx, path
        call fopen
        jnc .found
.skip:  mov ah, 4Fh
        int 21h
        jmp .next
.found: clc
        ret
.none:  mov di, path                    ; back to C:\LIB\MODULES\name.VMD
        mov si, moddir
        call strcpy
        mov si, fname
        call strcpy
        mov byte [di], 0
        stc
        ret

; open DS:DX for reading: long names first (INT 21h 716Ch), then 3Dh. CF on failure.
fopen:  push si
        mov si, dx
        mov ax, 716Ch
        xor bx, bx                      ; read, compatibility
        xor cx, cx
        mov dx, 1                       ; open if it exists
        stc
        int 21h
        jnc .got
        cmp ax, 2                       ; long names work and there's none by this one:
        je .no                          ; not a try as 8.3, where the name cut short may be
        cmp ax, 3                       ; another file (BRCMFMAC.BIN: some other chip's)
        jne .short
.no:    pop si
        stc
        ret
.got:   cmp ax, 7100h                   ; not supported
        je .short
        pop si
        clc
        ret
.short: mov dx, si
        mov ax, 3D00h
        int 21h
        pop si
        ret

; size of [fh] in DX:AX (and back to the start)
fsize:  mov bx, [fh]
        mov ax, 4202h
        xor cx, cx
        xor dx, dx
        int 21h
        push dx
        push ax
        mov ax, 4200h
        xor cx, cx
        xor dx, dx
        int 21h
        pop ax
        pop dx
        ret

err:    cmp ax, 9                       ; its init failed: CX = why
        jne .gen
        cmp cx, 11                      ; VMD_ERR_NODEV (src/vmd.h)
        jne .gen
        mov si, msg_nodev
        call putz
        jmp exit1
.gen:   push ax
        mov ax, 564Fh                   ; drop what's half loaded
        mov bl, 7
        call vmapi
        pop ax
        cmp ax, 10
        jb .k
        mov ax, 10
.k:     mov bx, ax
        shl bx, 1
        mov si, [errs + bx]
        call putz
        jmp exit1

; ---------------------------------------------------------------- helpers
skipsp: cmp byte [si], ' '
        je .n
        cmp byte [si], 9
        jne .r
.n:     inc si
        jmp skipsp
.r:     ret

; is the word at SI the keyword at DI (upper case, NUL-ended)? NC + SI past it
keyword:
        push si
.l:     mov al, [di]
        or al, al
        jz .end
        mov ah, [si]
        cmp ah, 'a'
        jb .u
        cmp ah, 'z'
        ja .u
        sub ah, 20h
.u:     cmp ah, al
        jne .no
        inc si
        inc di
        jmp .l
.end:   mov al, [si]
        cmp al, ' '
        je .yes
        cmp al, 13
        je .yes
.no:    pop si
        stc
        ret
.yes:   add sp, 2
        clc
        ret

strcpy: lodsb                           ; SI -> DI, without the NUL
        or al, al
        jz .e
        stosb
        jmp strcpy
.e:     ret

putz:   push ax                         ; an ASCIIZ string at SI to stdout
        push bx
        push cx
        push dx
        mov dx, si
        xor cx, cx
.l:     lodsb
        or al, al
        jz .w
        inc cx
        jmp .l
.w:     mov ah, 40h
        mov bx, 1
        int 21h
        pop dx
        pop cx
        pop bx
        pop ax
        ret

putdec: push ax                         ; AX in decimal
        push bx
        push cx
        push dx
        mov bx, 10
        xor cx, cx
.d:     xor dx, dx
        div bx
        push dx
        inc cx
        or ax, ax
        jnz .d
.p:     pop dx
        add dl, '0'
        mov ah, 2
        int 21h
        loop .p
        pop dx
        pop cx
        pop bx
        pop ax
        ret

usage:  mov si, msg_usage
        call putz
        jmp exit1
novm:   mov si, msg_novm
        call putz
exit1:  mov ax, 4C01h
        int 21h
exit0:  mov ax, 4C00h
        int 21h

%include "vmapi.inc"

kw_load     db "LOAD", 0
moddir      db "C:\LIB\MODULES\", 0
moddir_len  equ $ - moddir - 1
dirpat      db "C:\LIB\MODULES\*.*", 0
modext      db ".VMD", 0
fwdir       db "C:\LIB\FIRMWARE\", 0
crlf        db 13, 10, 0
msg_none    db "No modules loaded.", 13, 10, 0
msg_loading db "Loading ", 0
msg_fw      db "  firmware ", 0
msg_started db "Started: ", 0
msg_cards   db " card(s) found. VMNIC lists them.", 13, 10, 0
msg_nofile  db "Can't find it (C:\LIB\MODULES and the folders in it).", 13, 10, 0
msg_nomod   db "No such module (or it has no card or commands). VMMOD alone lists them.", 13, 10, 0
msg_nocard  db " (no network card).", 13, 10, 0
msg_nodev   db "It found no card it drives (LSPCI lists them).", 13, 10, 0
dot         db ".", 0
msg_gaveup  db 13, 10, "No answer: it's still busy. Try again later.", 13, 10, 0
msg_ctlerr  db "The module refused that.", 13, 10, 0
msg_novm    db "Not running under vmdos.", 13, 10, 0
msg_usage   db "VMMOD [LOAD name | name [args]]", 13, 10, 0
e0          db "OK", 13, 10, 0
e1          db "Out of memory.", 13, 10, 0
e2          db "Not a vmdos module.", 13, 10, 0
e3          db "Built for another version of vmdos.", 13, 10, 0
e4          db "It needs something this vmdos doesn't have (see DMESG).", 13, 10, 0
e5          db "Loaded already.", 13, 10, 0
e6          db "Nothing to start.", 13, 10, 0
e7          db "Read error.", 13, 10, 0
e8          db "No such module.", 13, 10, 0
e9          db "Its start failed (see DMESG).", 13, 10, 0
e10         db "Error.", 13, 10, 0
errs        dw e0, e1, e2, e3, e4, e5, e6, e7, e8, e9, e10

section .bss
tries   resb 1
given   resb 1
fname   resb 80
dta     resb 128
fh      resw 1
pbl     resb 1
fwname  resw 1
path    resb 260
line    resb 130
fwlist  resb 1024
buf     resb CHUNK
        resb 1024
stack_top:
