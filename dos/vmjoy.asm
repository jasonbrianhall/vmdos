; VMJOY.COM: gamepad buttons as keys. vmdos's game port has four buttons;
; the rest of a USB pad's (shoulders, Select, Start, ...) do nothing until
; they are given keys here, and any button (1-4 too) can press a key.
;
;   VMJOY                 the mapping screen: press a pad button, then the
;                         key for it (the button again: no key). S saves to
;                         C:\VMDOS\VMJOY.CFG, C clears all, Esc quits.
;   VMJOY /L [file]       load the saved keys (AUTOEXEC.BAT does at boot)
;   VMJOY A5=39 B10=1C    set keys: joystick, button 1-32, set-1 scancode
;                         in hex (1xx: E0-prefixed; 0: none)
;   VMJOY /C              no keys for any button
;   VMJOY file            the mapping screen, saving to another file
;
; The file is text, one A5=39 per line (';' starts a comment): loading it
; replaces every key. INT 2Fh AX=564Ah (usb.cpp, joy_api): BH = pad;
; BL=0 AX = buttons (0: no pad), DX:CX pressed; BL=1 button CL presses key
; DX; BL=2 AX = button CL's key; BL=3 CL=1 no keys while mapping; BL=4
; clear all. BX = 'VM' on return.
        org 100h

start:  cld
        mov si, 81h
.tok:   call skipsp
        cmp al, 13
        je .args
        cmp al, '/'
        jne .notopt
        mov al, [si + 1]
        or al, 20h
        add si, 2
        cmp al, 'l'
        jne .o2
        mov byte [f_load], 1
        jmp .tok
.o2:    cmp al, 'c'
        jne .o3
        mov byte [f_clear], 1
        jmp .tok
.o3:    jmp usage
.notopt:
        call find_eq                    ; A5=39?
        jc .file
        call check_vm
        call parse_map                  ; SI past it; CF bad
        jc usage
        mov byte [f_set], 1
        jmp .tok
.file:  mov di, cfgname                 ; another file name
.fc:    lodsb
        cmp al, ' '
        jbe .fe
        stosb
        jmp .fc
.fe:    mov byte [di], 0
        dec si
        mov byte [f_named], 1
        jmp .tok

.args:  call check_vm
        cmp byte [f_clear], 0
        je .a1
        mov bl, 4
        call api
.a1:    cmp byte [f_load], 0
        je .a2
        call load_file
.a2:    mov al, [f_clear]
        or al, [f_load]
        or al, [f_set]
        jz ui
        mov ax, 4C00h
        int 21h

usage:  mov dx, m_usage
        mov ah, 9
        int 21h
        mov ax, 4C01h
        int 21h

; ---------------------------------------------------------------- helpers

skipsp: lodsb                           ; the next non-blank in AL, SI at it
        cmp al, ' '
        je skipsp
        cmp al, 9
        je skipsp
        dec si
        ret

; An '=' in the word at SI? CF: no.
find_eq:
        push si
.f:     lodsb
        cmp al, '='
        je .y
        cmp al, ' '
        ja .f
        pop si
        stc
        ret
.y:     pop si
        clc
        ret

; A5=39 at SI (from the command line or the file): set it. CF: not one.
parse_map:
        lodsb
        or al, 20h
        sub al, 'a'
        cmp al, 1
        ja .bad
        mov [p_pad], al
        xor cx, cx                      ; the button, decimal
.d:     lodsb
        cmp al, '='
        je .eq
        sub al, '0'
        cmp al, 9
        ja .bad
        xchg ax, cx
        mov ah, 10
        mul ah
        xor ch, ch
        add cx, ax
        jmp .d
.eq:    jcxz .bad
        cmp cx, 32
        ja .bad
        dec cx
        mov [p_btn], cl
        xor dx, dx                      ; the key, hex
        xor di, di
.h:     lodsb
        call hexval
        jc .he
        shl dx, 4
        or dl, al
        inc di
        jmp .h
.he:    dec si
        or di, di
        jz .bad
        and dx, 17Fh
        mov bh, [p_pad]
        mov cl, [p_btn]
        mov bl, 1
        call api
        clc
        ret
.bad:   stc
        ret

hexval: cmp al, '0'                     ; AL a hex digit -> 0-15, CF: not one
        jb .no
        cmp al, '9'
        jbe .dig
        or al, 20h
        cmp al, 'a'
        jb .no
        cmp al, 'f'
        ja .no
        sub al, 'a' - 10
        clc
        ret
.dig:   sub al, '0'
        clc
        ret
.no:    stc
        ret

%include "vmapi.inc"

api:    push ax                         ; INT 2Fh AX=564Ah, BL fn, BH pad
        mov ax, 564Ah
        call vmapi
        pop bx                          ; (AX's old value: dropped)
        ret

check_vm:
        pusha
        xor bx, bx
        mov ax, 564Ah
        call vmapi
        cmp bx, 564Dh
        popa
        je .ok
        mov dx, m_novm
        mov ah, 9
        int 21h
        mov ax, 4C01h
        int 21h
.ok:    ret

; ---------------------------------------------------------------- the file

load_file:
        mov dx, cfgname
        mov ax, 3D00h
        int 21h
        jnc .open
        cmp byte [f_named], 0           ; the usual one not there: nothing to load
        je .ret
        mov dx, m_noload
        mov ah, 9
        int 21h
.ret:   ret
.open:  mov bx, ax
        mov dx, fbuf
        mov cx, FBUF_MAX - 1
        mov ah, 3Fh
        int 21h
        jnc .rd
        xor ax, ax
.rd:    mov di, fbuf
        add di, ax
        mov byte [di], 0
        mov ah, 3Eh
        int 21h
        mov bl, 4                       ; the file is the whole set
        call api
        mov si, fbuf
.line:  lodsb                           ; at a word's start or a blank
        or al, al
        jz .done
        cmp al, ';'
        je .comment
        cmp al, ' '
        jbe .line
        dec si
        call find_eq
        jc .skip
        call parse_map
        jnc .line
.skip:  lodsb                           ; not one of ours: to the next blank
        or al, al
        jz .done
        cmp al, ' '
        ja .skip
        jmp .line
.comment:
        lodsb
        or al, al
        jz .done
        cmp al, 10
        jne .comment
        jmp .line
.done:  ret

; S: write every key to the file. CF: couldn't.
save_file:
        mov di, fbuf
        mov si, s_head
        call strcpy
        xor bx, bx                      ; BH pad, BL button
.b:     push bx
        mov cl, bl
        mov bl, 2
        call api
        pop bx
        or ax, ax
        jz .next
        push ax
        mov al, 'A'
        add al, bh
        stosb
        mov al, bl
        inc al
        call dec_to_di
        mov al, '='
        stosb
        pop ax
        call hex_to_di
        mov ax, 0A0Dh
        stosw
.next:  inc bl
        cmp bl, 32
        jb .b
        xor bl, bl
        inc bh
        cmp bh, 2
        jb .b
        mov dx, cfgname
        xor cx, cx
        mov ah, 3Ch
        int 21h
        jc .ret
        mov bx, ax
        mov cx, di
        sub cx, fbuf
        mov dx, fbuf
        mov ah, 40h
        int 21h
        pushf
        mov ah, 3Eh
        int 21h
        popf
.ret:   ret

strcpy: lodsb                           ; SI to DI, not the 0
        or al, al
        jz .r
        stosb
        jmp strcpy
.r:     ret

dec_to_di:                              ; AL (1-99) in decimal
        aam                             ; AH tens, AL ones
        or ah, ah
        jz .one
        xchg al, ah
        add al, '0'
        stosb
        mov al, ah
.one:   add al, '0'
        stosb
        ret

hex_to_di:                              ; AX in hex, two digits at least
        push bx
        push cx
        push dx
        mov cx, 4
        mov dx, ax
        xor bx, bx                      ; digits written
.h:     rol dx, 4
        mov al, dl
        and al, 15
        cmp cx, 2
        jbe .w
        or al, al
        jnz .w
        or bx, bx
        jz .s
.w:     inc bx
        add al, '0'
        cmp al, '9'
        jbe .p
        add al, 'A' - '0' - 10
.p:     stosb
.s:     loop .h
        pop dx
        pop cx
        pop bx
        ret

; ---------------------------------------------------------------- the screen

ui:     mov ah, 0Fh                     ; columns and rows
        int 10h
        cmp ah, 80
        jb .narrow
        push ds
        xor ax, ax
        mov ds, ax
        mov al, [484h]
        pop ds
        or al, al
        jnz .rows
        mov al, 24
.rows:  cmp al, 24
        jae .wide
.narrow:
        mov dx, m_small
        mov ah, 9
        int 21h
        mov ax, 4C01h
        int 21h
.wide:  mov [rows], al
        mov bl, 3                       ; no keys from the buttons meanwhile
        mov cl, 1
        call api
        mov word [msg], m_main
        mov byte [dirty], 1
        mov byte [sel], 0FFh

.loop:  call poll_pads                  ; CF: a button newly pressed (AL pad, AH button)
        jnc .nopress
        cmp byte [sel], 0FFh
        je .pick
        cmp al, [sel]                   ; the same button again: no key
        jne .pick
        cmp ah, [sel + 1]
        jne .pick
        mov bh, al
        mov cl, ah
        xor dx, dx
        mov bl, 1
        call api
        mov byte [sel], 0FFh
        mov word [msg], m_main
        mov word [status], m_none
        mov byte [dirty], 1
        jmp .nopress
.pick:  mov [sel], ax
        mov word [msg], 0               ; the "press a key" line
        mov word [status], 0
        mov byte [dirty], 1
        call flush_keys
        call mods
        mov [lastmods], al
.nopress:
        cmp byte [dirty], 0
        je .keys
        call draw
        mov byte [dirty], 0
.keys:  cmp byte [sel], 0FFh
        je .mainkeys
        call read_code                  ; AX = the key's scancode, 0 none yet
        or ax, ax
        jz .idle
        mov dx, ax
        mov bh, [sel]
        mov cl, [sel + 1]
        mov bl, 1
        call api
        mov byte [sel], 0FFh
        mov word [msg], m_main
        mov word [status], 0
        mov byte [dirty], 1
        call flush_keys
        jmp .idle
.mainkeys:
        mov ah, 11h
        int 16h
        jz .idle
        mov ah, 10h
        int 16h
        cmp al, 27
        je .quit
        or al, 20h
        cmp al, 'q'
        je .quit
        cmp al, 'c'
        jne .k2
        mov bl, 4
        call api
        mov word [status], m_cleared
        mov byte [dirty], 1
        jmp .idle
.k2:    cmp al, 's'
        jne .idle
        call save_file
        mov word [status], m_saved
        jnc .k3
        mov word [status], m_nosave
.k3:    mov byte [dirty], 1
.idle:  sti
        hlt                             ; until the next interrupt (vmdos: idle)
        jmp .loop

.quit:  mov bl, 3                       ; keys again
        xor cl, cl
        call api
        mov ax, 0600h                   ; clear, cursor home
        mov bh, 07h
        xor cx, cx
        mov dh, [rows]
        mov dl, 79
        int 10h
        mov ah, 2
        xor bh, bh
        xor dx, dx
        int 10h
        mov ax, 4C00h
        int 21h

; Both pads' state; dirty if it changed. CF and AL pad, AH button (0-31):
; a button newly pressed (the first one).
poll_pads:
        xor bp, bp                      ; BP: pad
        mov word [newp], 0FFFFh
.p:     mov bx, bp
        mov bh, bl
        xor bl, bl
        call api                        ; AX buttons, DX:CX pressed
        mov si, bp
        cmp al, [count + si]
        je .c
        mov [count + si], al
        mov byte [dirty], 1
.c:     shl si, 2
        mov di, cx                      ; newly pressed: DX:DI & ~old
        mov ax, [pressed + si]
        not ax
        and di, ax
        mov ax, [pressed + si + 2]
        not ax
        and ax, dx
        cmp cx, [pressed + si]
        jne .ch
        cmp dx, [pressed + si + 2]
        je .n
.ch:    mov [pressed + si], cx
        mov [pressed + si + 2], dx
        mov byte [dirty], 1
.n:     cmp word [newp], 0FFFFh
        jne .next
        xor cx, cx                      ; the lowest new one
.bit:   test di, 1
        jnz .found
        shr ax, 1
        rcr di, 1
        inc cx
        cmp cx, 32
        jb .bit
        jmp .next
.found: mov bx, bp
        mov [newp], bl
        mov [newp + 1], cl
.next:  inc bp
        cmp bp, 2
        jb .p
        mov ax, [newp]
        cmp ax, 0FFFFh
        je .none
        stc
        ret
.none:  clc
        ret

flush_keys:
        mov ah, 11h
        int 16h
        jz .r
        mov ah, 10h
        int 16h
        jmp flush_keys
.r:     ret

; The modifiers held, a bit each: RShift LShift LCtrl LAlt RCtrl RAlt.
mods:   push ds
        xor ax, ax
        mov ds, ax
        mov al, [417h]
        and al, 3
        mov ah, [418h]
        and ah, 3
        shl ah, 2
        or al, ah
        mov ah, [496h]
        and ah, 0Ch
        shl ah, 2
        or al, ah
        pop ds
        ret

; A key pressed: AX = its set-1 scancode (1xx E0-prefixed), 0 none yet.
read_code:
        call mods                       ; a modifier alone?
        mov ah, [lastmods]
        mov [lastmods], al
        not ah
        and al, ah
        jz .bios
        mov si, modcodes
.m:     shr al, 1
        jc .mod
        add si, 2
        jmp .m
.mod:   mov ax, [si]
        ret
.bios:  mov ah, 11h
        int 16h
        jz .none
        mov ah, 10h
        int 16h
        cmp ah, 0E0h                    ; keypad Enter, keypad /
        jne .e1
        mov ax, 11Ch
        cmp al, 2Fh
        jne .r
        mov ax, 135h
        ret
.e1:    cmp ah, 85h                     ; F11, F12
        jne .e2
        mov ax, 57h
        ret
.e2:    cmp ah, 86h
        jne .e3
        mov ax, 58h
        ret
.e3:    cmp al, 0E0h                    ; the grey keys
        mov al, ah
        mov ah, 1
        je .r
        xor ah, ah
        cmp al, 58h
        ja .none                        ; Alt/Ctrl combinations: not keys of their own
.r:     ret
.none:  xor ax, ax
        ret

; ---------------------------------------------------------------- drawing

gotoxy: push ax                         ; DH row, DL column
        push bx
        mov ah, 2
        xor bh, bh
        int 10h
        pop bx
        pop ax
        ret

putc:   push ax                         ; AL
        push bx
        mov ah, 0Eh
        xor bh, bh
        int 10h
        pop bx
        pop ax
        ret

puts:   lodsb                           ; SI, 0-terminated
        or al, al
        jz .r
        call putc
        jmp puts
.r:     ret

; DI's text (made by dec_to_di/hex_to_di into tbuf) out
puttbuf:
        mov byte [di], 0
        mov si, tbuf
        jmp puts

draw:   mov ax, 0600h
        mov bh, 07h
        xor cx, cx
        mov dh, [rows]
        mov dl, 79
        int 10h
        xor dx, dx
        call gotoxy
        mov si, m_title
        call puts
        xor bp, bp                      ; pad
.pad:   mov dh, 2
        mov ax, bp
        mov dl, 40
        mul dl
        mov dl, al
        call gotoxy
        mov si, m_joy
        call puts
        mov al, 'A'
        add ax, bp
        call putc
        mov al, ':'
        call putc
        mov al, ' '
        call putc
        mov al, [count + bp]
        or al, al
        jnz .has
        mov si, m_nopad
        call puts
        jmp .nextpad
.has:   mov di, tbuf
        call dec_to_di
        call puttbuf
        mov si, m_buttons
        call puts
        xor bx, bx                      ; button
.btn:   cmp bl, [count + bp]
        jae .nextpad
        mov dh, bl                      ; row 4 + n%16, column pad*40 + n/16*20
        and dh, 15
        add dh, 4
        mov ax, bp
        mov dl, 40
        mul dl
        mov dl, al
        test bl, 16
        jz .col
        add dl, 20
.col:   call gotoxy
        mov si, bp                      ; '*' pressed, '>' chosen, else ' '
        shl si, 2
        mov ax, [pressed + si]
        mov dx, [pressed + si + 2]
        mov cl, bl
        cmp cl, 16
        jb .lo
        mov ax, dx
        sub cl, 16
.lo:    shr ax, cl
        test al, 1
        mov al, ' '
        jz .sel
        mov al, '*'
.sel:   mov cx, bp
        cmp cl, [sel]
        jne .mk
        cmp bl, [sel + 1]
        jne .mk
        mov al, '>'
.mk:    call putc
        mov al, bl
        inc al
        mov di, tbuf
        cmp al, 10
        jae .two
        mov byte [di], ' '
        inc di
.two:   call dec_to_di
        mov al, ' '
        stosb
        call puttbuf
        push bx                         ; its key
        mov cl, bl
        mov bx, bp
        mov bh, bl
        mov bl, 2
        call api
        pop bx
        or ax, ax
        jnz .key
        mov si, m_port
        cmp bl, 4
        jb .p
        mov si, m_dash
.p:     call puts
        jmp .nextbtn
.key:   push ax
        call keyname
        or si, si
        jz .noname
        call puts
        mov al, ' '
        call putc
.noname:
        pop ax
        mov di, tbuf
        call hex_to_di
        call puttbuf
.nextbtn:
        inc bl
        jmp .btn
.nextpad:
        inc bp
        cmp bp, 2
        jb .pad

        mov dh, 21                      ; the prompt
        xor dl, dl
        call gotoxy
        mov si, [msg]
        or si, si
        jnz .msg
        mov si, m_joy                   ; "Joystick A button 5: press the key ..."
        call puts
        mov al, 'A'
        add al, [sel]
        call putc
        mov si, m_button
        call puts
        mov al, [sel + 1]
        inc al
        mov di, tbuf
        call dec_to_di
        call puttbuf
        mov si, m_presskey
.msg:   call puts
        mov dh, 22
        xor dl, dl
        call gotoxy
        mov si, m_help
        cmp byte [sel], 0FFh
        je .help
        mov si, m_help2
.help:  call puts
        mov dh, 23
        xor dl, dl
        call gotoxy
        mov si, [status]
        or si, si
        jz .nostat
        call puts
        cmp si, m_saved_end             ; "saved in" then the name
        jne .nostat
        mov si, cfgname
        call puts
.nostat:
        mov dh, [rows]                  ; the cursor out of the way
        mov dl, 79
        jmp gotoxy

; AX scancode: SI its name, 0 none known
keyname:
        mov si, names
        cmp ax, 58h
        ja .ext
        mov cx, ax
        or cx, cx
        jz .no
        dec cx
        jz .r
.skip:  lodsb                           ; past CX names
        or al, al
        jnz .skip
        loop .skip
.r:     ret
.ext:   mov si, xnames
        mov dx, ax
.x:     mov cx, [si]
        or cx, cx
        jz .no
        add si, 2
        cmp cx, dx
        je .r
.xs:    lodsb
        or al, al
        jnz .xs
        jmp .x
.no:    xor si, si
        ret

; ---------------------------------------------------------------- data

modcodes dw 36h, 2Ah, 1Dh, 38h, 11Dh, 138h

names   db 'Esc',0,'1',0,'2',0,'3',0,'4',0,'5',0,'6',0,'7',0,'8',0,'9',0,'0',0
        db '-',0,'=',0,'Bksp',0,'Tab',0,'Q',0,'W',0,'E',0,'R',0,'T',0,'Y',0
        db 'U',0,'I',0,'O',0,'P',0,'[',0,']',0,'Enter',0,'LCtrl',0,'A',0,'S',0
        db 'D',0,'F',0,'G',0,'H',0,'J',0,'K',0,'L',0,';',0,"'",0,'`',0
        db 'LShift',0,'\',0,'Z',0,'X',0,'C',0,'V',0,'B',0,'N',0,'M',0,',',0
        db '.',0,'/',0,'RShift',0,'Kp*',0,'LAlt',0,'Space',0,'CapsLk',0
        db 'F1',0,'F2',0,'F3',0,'F4',0,'F5',0,'F6',0,'F7',0,'F8',0,'F9',0,'F10',0
        db 'NumLk',0,'ScrLk',0,'Kp7',0,'Kp8',0,'Kp9',0,'Kp-',0,'Kp4',0,'Kp5',0
        db 'Kp6',0,'Kp+',0,'Kp1',0,'Kp2',0,'Kp3',0,'Kp0',0,'Kp.',0,'SysRq',0
        db '?',0,'<>',0,'F11',0,'F12',0
xnames  dw 11Ch
        db 'KpEnter',0
        dw 11Dh
        db 'RCtrl',0
        dw 135h
        db 'Kp/',0
        dw 137h
        db 'PrtSc',0
        dw 138h
        db 'RAlt',0
        dw 147h
        db 'Home',0
        dw 148h
        db 'Up',0
        dw 149h
        db 'PgUp',0
        dw 14Bh
        db 'Left',0
        dw 14Dh
        db 'Right',0
        dw 14Fh
        db 'End',0
        dw 150h
        db 'Down',0
        dw 151h
        db 'PgDn',0
        dw 152h
        db 'Ins',0
        dw 153h
        db 'Del',0
        dw 15Bh
        db 'LWin',0
        dw 15Ch
        db 'RWin',0
        dw 15Dh
        db 'Menu',0
        dw 0

m_title db 'VMJOY: gamepad buttons as keys   (* pressed)',0
m_joy   db 'Joystick ',0
m_nopad db 'not connected',0
m_buttons db ' buttons',0
m_button db ' button ',0
m_port  db '(game port)',0
m_dash  db '-',0
m_presskey db ': press its key (the button again: no key)',0
m_main  db 'Press a button on the pad to give it a key.',0
m_help  db 'S save   C clear all   Esc quit',0
m_help2 db 'Any key, Shift, Ctrl and Alt too.',0
m_none  db 'No key for it now.',0
m_cleared db 'Every key cleared (S saves that too).',0
m_saved db 'Saved in ',0
m_saved_end equ m_saved + 10            ; (puts leaves SI past the 0)
m_nosave db "Couldn't save the file.",0
m_usage db 'VMJOY: gamepad buttons as keys.', 13, 10
        db '  VMJOY                the mapping screen (S saves to C:\VMDOS\VMJOY.CFG)', 13, 10
        db '  VMJOY /L [file]      load the saved keys', 13, 10
        db '  VMJOY A5=39 B10=1C   joystick, button, set-1 scancode in hex (0: none)', 13, 10
        db '  VMJOY /C             no keys for any button', 13, 10, '$'
m_novm  db 'VMJOY: not running under vmdos (or an older one)', 13, 10, '$'
m_noload db "VMJOY: can't read that file", 13, 10, '$'
m_small db 'VMJOY: needs a screen of 80x25 or more', 13, 10, '$'
s_head  db '; VMJOY: gamepad buttons as keys (VMJOY /L loads this)', 13, 10, 0

cfgname db 'C:\VMDOS\VMJOY.CFG', 0
        times 80 db 0
f_load  db 0
f_clear db 0
f_set   db 0
f_named db 0
p_pad   db 0
p_btn   db 0
rows    db 24
dirty   db 0
lastmods db 0
sel     dw 0FFFFh                       ; pad, button chosen (FFh: none)
newp    dw 0
msg     dw 0
status  dw 0
count   db 0, 0
pressed dd 0, 0
tbuf    times 16 db 0

FBUF_MAX equ 2048
fbuf:                                   ; (past the end of the file: the load/save buffer)
