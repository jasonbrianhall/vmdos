; VMSB.COM: which Sound Blaster vmdos shows DOS programs, what it plays
; through, and the mic.
;   VMSB 16       a Sound Blaster 16 (DSP 4.05, 16-bit sound on DMA 5)
;   VMSB PRO      a Sound Blaster Pro 2.0 (DSP 3.02; the default)
;   VMSB          show which, then the menu of sound outputs
;   VMSB MIC      mic level meter for 10 s (talk into it); Esc stops
;   VMSB BOOST n  mic boost, n dB (0, 10, 20, 30: the codec rounds it;
;                 a USB mic: 0-40, applied to its samples)
;   VMSB OUT      the menu: a number plays through that output at once, Up /
;                 Down and Enter too, Esc closes it. Redirected (or on a
;                 screen it doesn't fit): a list, * marks the one playing
;   VMSB OUT n    play through output n
;   VMSB OUT HDMI | HDA | USB | AC97 | SB | SPEAKER   the same, by kind
;                 (HDA: speakers/headphones; SPEAKER: the PC speaker)
; Prints the BLASTER line to match; exits with errorlevel 16 or 2.
; VMSB OUT exits with the number of the output playing, 255 if it couldn't.
; (INT 2Fh AX=5642h, BX = 0 ask / 2 / 16 / 1 mic stats / 3 boost CX dB /
;  7 list outputs / 8 play through CX;
;  returns BX = 'VM'.)
        org 100h
        mov si, 81h
.skip:  lodsb
        cmp al, ' '
        je .skip
        cmp al, 9
        je .skip
        cmp al, 13
        je bare
        xor bx, bx
        cmp al, '1'
        jne .p
        mov bx, 16
        jmp model
.p:     or al, 20h
        cmp al, 'p'
        jne .m
        mov bx, 2
        jmp model
.m:     cmp al, 'm'
        je mic
        cmp al, 'b'
        je boost
        cmp al, 'o'
        je output
        jmp model

model:  mov ax, 5642h
        call vmapi
        cmp bx, 564Dh
        jne novm
        push ax
        mov dx, pro
        cmp al, 16
        jne .show
        mov dx, sb16
.show:  mov ah, 9
        int 21h
        pop ax
        mov ah, 4Ch
        int 21h

bare:   mov ax, 5642h
        xor bx, bx
        call vmapi
        cmp bx, 564Dh
        jne novm
        push ax
        mov dx, pro
        cmp al, 16
        jne .show
        mov dx, sb16
.show:  mov ah, 9
        int 21h
        call menu
        pop ax
        mov ah, 4Ch
        int 21h

novm:   mov dx, msg_novm
        mov ah, 9
        int 21h
        mov ax, 4C00h
        int 21h

; ---- VMSB OUT
output: lodsb                           ; to the end of the word
        cmp al, 13
        je omenu
        cmp al, ' '
        je .sp
        cmp al, 9
        jne output
.sp:    lodsb
        cmp al, ' '
        je .sp
        cmp al, 9
        je .sp
        cmp al, 13
        je omenu
        cmp al, '0'
        jb .bad
        cmp al, '9'
        ja .word
        xor cx, cx                      ; a number
.d:     sub al, '0'
        cbw
        xchg ax, cx
        mov dl, 10
        mul dl
        add cx, ax
        lodsb
        cmp al, '0'
        jb .dend
        cmp al, '9'
        ja .bad
        cmp cx, 25                      ; far past the last one (and CX < 100h)
        jb .d
.bad:   mov dx, msg_ousage
        jmp ofail
.dend:  jcxz .bad
        cmp cx, 100h
        jae .bad
        jmp opick
.word:  dec si
        mov di, kinds                   ; a kind: db code, 'name', 0
.k:     mov cl, [di]
        cmp cl, 0FFh
        je .bad
        inc di
        push si
.c:     mov ah, [di]
        inc di
        lodsb
        or ah, ah
        jz .kend
        cmp al, 'A'
        jb .cmp
        cmp al, 'Z'
        ja .cmp
        or al, 20h
.cmp:   cmp al, ah
        je .c
.skip:  cmp byte [di], 0                ; no: past this name
        je .z
        inc di
        jmp .skip
.z:     inc di
        pop si
        jmp .k
.kend:  cmp al, ' '                     ; the whole word?
        ja .no
        pop si
        mov ch, 1
        jmp opick
.no:    pop si
        jmp .k

omenu:  call menu
        jc olist
        mov al, [cur]
        mov ah, 4Ch
        int 21h

opick:  call switch
        jc novm
        mov dx, msg_onone
        cmp al, 1
        jne ofail
        or cx, cx
        jz olist
        mov dx, msg_ofail
ofail:  mov ah, 9
        int 21h
        mov ax, 4CFFh
        int 21h

; Play through CX. CF: not vmdos; AL = 1 if there's such an output, and then
; CX = 0 done, else it wouldn't start.
switch: mov ax, 5642h
        mov bx, 8
        call vmapi
        cmp bx, 564Dh
        stc
        jne .ret
        cmp ax, 1                       ; (an older vmdos answers 2 or 16)
        jne .no
        xor ax, ax                      ; the switch is made at a timer tick
        mov es, ax
        mov si, [es:46Ch]
.w:     call oget
        cmp cx, 1
        jne .done
        xor ax, ax
        mov es, ax
        mov ax, [es:46Ch]
        sub ax, si
        cmp ax, 91                      ; 5 s
        jb .w
.done:  mov al, 1
        clc
.ret:   ret
.no:    xor al, al                      ; (CF clear)
        ret

oget:   mov ax, 5642h                   ; AX = playing, CX = state, DX = count
        mov bx, 7
        mov cx, MAXOUT
        push cs
        pop es
        mov di, names
        mov dx, 0FFFFh                  ; (stays: an older vmdos)
        call vmapi
        ret

; ---- the menu. CF set: not shown (redirected, no outputs, no room).
BOXW    equ 74
menu:   mov ax, 4400h                   ; stdout and stdin the console?
        mov bx, 1
        int 21h
        jc .no
        and dl, 82h
        cmp dl, 82h
        jne .no
        mov ax, 4400h
        xor bx, bx
        int 21h
        jc .no
        and dl, 81h
        cmp dl, 81h
        jne .no
        call oget
        cmp bx, 564Dh
        jne .no
        cmp dx, 0FFFFh
        je .no
        or dx, dx
        jz .no
        mov [cur], ax
        mov [count], dx
        mov [sel], ax
        or ax, ax
        jnz .have
        inc word [sel]
.have:  mov ah, 0Fh
        int 10h
        mov [page], bh
        and al, 7Fh
        mov cl, 1Fh                     ; white on blue, the bar black on cyan
        mov ch, 30h
        cmp al, 7
        jne .color
        mov cx, 7007h
        jmp .text
.color: cmp al, 3
        ja .no
.text:  mov [attr], cx
        sub ah, BOXW                    ; centered
        jb .no
        shr ah, 1
        mov [left_], ah
        push es
        mov cx, 40h
        mov es, cx
        mov al, [es:84h]
        pop es
        or al, al
        jnz .rows
        mov al, 24
.rows:  inc al
        mov ah, [count]
        add ah, 5
        mov [high_], ah
        sub al, ah
        jnb .fits
.no:    stc
        ret
.fits:  shr al, 1
        mov [top], al
        mov ah, 3                       ; the cursor, hidden meanwhile
        mov bh, [page]
        int 10h
        mov [curpos], dx
        mov [curshape], cx
        mov ah, 1
        mov cx, 2000h
        int 10h
        mov bp, 0                       ; what's under the box
        call under
        mov word [status], msg_help
.draw:  call draw
.key:   mov ah, 1
        int 16h
        jnz .got
        call oget                       ; USB plugged in, Ctrl+Shift+F2 ...
        cmp dx, [count]
        jne .again
        cmp ax, [cur]
        je .idle
        mov [cur], ax
        jmp .draw
.idle:  push es                         ; until the next tick
        xor ax, ax
        mov es, ax
        mov bx, [es:46Ch]
.w:     mov ah, 1
        int 16h
        jnz .wend
        cmp bx, [es:46Ch]
        je .w
.wend:  pop es
        jmp .key
.again: call close                      ; more outputs: another box
        jmp menu
.got:   xor ah, ah
        int 16h
        cmp al, 27
        je .esc
        cmp al, 13
        je .enter
        cmp ah, 48h
        je .up
        cmp ah, 50h
        je .down
        cmp al, '1'
        jb .key
        cmp al, '9'
        ja .key
        sub al, '0'
        cbw
        cmp ax, [count]
        ja .key
        mov [sel], ax
.enter: mov word [status], msg_wait
        call draw
        mov cx, [sel]
        call switch
        mov word [status], msg_help
        jc .after
        cmp al, 1
        jne .bad
        jcxz .after
.bad:   mov word [status], msg_bad
.after: call oget
        cmp dx, [count]
        jne .again
        mov [cur], ax
        jmp .draw
.up:    mov ax, [sel]
        dec ax
        jnz .set
        mov ax, [count]
        jmp .set
.down:  mov ax, [sel]
        inc ax
        cmp ax, [count]
        jbe .set
        mov ax, 1
.set:   mov [sel], ax
        mov word [status], msg_help
        jmp .draw
.esc:   call close
        clc
        ret

close:  mov bp, 1
        call under
        mov ah, 1
        mov cx, [curshape]
        int 10h
        mov dx, [curpos]
        mov ah, 2
        mov bh, [page]
        int 10h
        ret

under:  mov di, saved                   ; BP 0: save what's under the box, 1: put it back
        mov dh, [top]
        mov ch, [high_]
.row:   mov dl, [left_]
        mov cl, BOXW
.col:   or bp, bp
        jnz .put
        mov ah, 2
        mov bh, [page]
        int 10h
        mov ah, 8
        int 10h
        mov [di], ax
        inc dl
        jmp .next
.put:   mov ax, [di]
        mov bl, ah
        call cell
.next:  add di, 2
        dec cl
        jnz .col
        inc dh
        dec ch
        jnz .row
        ret

cell:   push ax                         ; AL in colors BL at DH, DL; DL + 1
        push bx
        push cx
        mov bh, [page]
        mov ah, 2
        int 10h
        mov ah, 9
        mov cx, 1
        int 10h
        inc dl
        pop cx
        pop bx
        pop ax
        ret

edge:   push si                         ; a line of the box: AH left, AL middle, BH right;
        mov dl, [left_]                 ; text at SI ('$' ends it) from the 3rd column
        push ax
        mov al, ah
        call cell
        pop ax
        call cell
        mov cx, BOXW - 3
.t:     cmp byte [si], '$'
        je .fill
        push ax
        lodsb
        call cell
        pop ax
        dec cx
        jmp .t
.fill:  call cell
        loop .fill
        mov al, bh
        call cell
        inc dh
        pop si
        ret

draw:   mov bl, [attr]
        mov dh, [top]
        mov si, msg_title
        mov ax, 0C9CDh
        mov bh, 0BBh
        call edge
        mov si, msg_empty
        mov ax, 0BA20h
        mov bh, 0BAh
        call edge
        mov bp, 1
        mov di, names
.item:  mov si, line                    ; "* 1  name"
        mov byte [si], ' '
        cmp bp, [cur]
        jne .n
        mov byte [si], '*'
.n:     mov byte [si + 1], ' '
        mov ax, bp
        mov cl, 10
        div cl                          ; AL tens, AH ones
        add ax, 3030h
        cmp al, '0'
        jne .tens
        mov al, ' '
.tens:  mov [si + 2], ax
        mov word [si + 4], '  '
        add si, 6
        push di
.c:     mov al, [di]
        inc di
        or al, al
        jz .e
        mov [si], al
        inc si
        jmp .c
.e:     mov byte [si], '$'
        pop di
        mov si, line
        mov ax, 0BA20h
        mov bh, 0BAh
        push dx
        call edge
        pop dx
        cmp bp, [sel]
        jne .plain
        push bx                         ; the bar, inside the edges
        mov dl, [left_]
        inc dl
        mov bl, [attr + 1]
        mov al, ' '
        call cell
        mov cx, BOXW - 3
.b:     mov al, ' '
        cmp byte [si], '$'
        je .bp
        lodsb
.bp:    call cell
        loop .b
        pop bx
.plain: inc dh
        add di, 64
        inc bp
        cmp bp, [count]
        jbe .item
        mov si, msg_empty
        mov ax, 0BA20h
        mov bh, 0BAh
        call edge
        mov si, [status]
        mov ax, 0BA20h
        call edge
        mov si, msg_empty
        mov ax, 0C8CDh
        mov bh, 0BCh
        jmp edge

olist:  call oget
        cmp bx, 564Dh
        jne novm
        cmp dx, 0FFFFh
        jne .new
        mov dx, msg_old
        jmp ofail
.new:   mov [cur], ax
        mov [count], dx
        mov bp, 1
        mov dx, msg_ohead
        cmp word [count], 0
        jne .head
        mov dx, msg_ozero
.head:  mov ah, 9
        int 21h
        mov si, names
.o:     cmp bp, [count]
        ja .end
        mov dl, ' '
        cmp bp, [cur]
        jne .mark
        mov dl, '*'
.mark:  mov ah, 2
        int 21h
        mov ax, bp
        call pnum3
        mov dl, ' '
        mov ah, 2
        int 21h
        int 21h
        push si
.c:     lodsb
        or al, al
        jz .e
        mov dl, al
        mov ah, 2
        int 21h
        jmp .c
.e:     pop si
        add si, 64
        mov dx, crlf
        mov ah, 9
        int 21h
        inc bp
        jmp .o
.end:   mov al, [cur]
        mov ah, 4Ch
        int 21h

boost:  lodsb                           ; skip to the number
        cmp al, 13
        je .num
        cmp al, '0'
        jb boost
        cmp al, '9'
        ja boost
        dec si
.num:   xor cx, cx
.d:     lodsb
        cmp al, '0'
        jb .go
        cmp al, '9'
        ja .go
        sub al, '0'
        cbw
        xchg ax, cx
        mov dx, 10
        mul dx
        add cx, ax
        jmp .d
.go:    mov ax, 5642h
        mov bx, 3
        call vmapi
        cmp bx, 564Dh
        jne novm
        cmp ax, 0FFFFh
        jne .ok
        mov dx, msg_nomic
        mov ah, 9
        int 21h
        mov ax, 4C00h
        int 21h
.ok:    push ax
        mov dx, msg_boost
        mov ah, 9
        int 21h
        pop ax
        call pnum
        mov dx, msg_db
        mov ah, 9
        int 21h
        mov ax, 4C00h
        int 21h

mic:    mov ax, 5642h                   ; reset the counters, and which input
        mov bx, 1
        call vmapi
        cmp bx, 564Dh
        jne novm
        or ax, ax
        jnz .have
        mov dx, msg_nomic
        mov ah, 9
        int 21h
        mov ax, 4C00h
        int 21h
.have:  mov dx, src_jack
        cmp ax, 2
        jb .s
        mov dx, src_int
        je .s
        mov dx, src_line
        cmp ax, 4
        jb .s
        mov dx, src_usb
.s:     mov ah, 9
        int 21h
        mov word [left], 40             ; 40 x 1/4 s
.loop:  xor ax, ax                      ; wait ~1/4 s (5 ticks)
        mov es, ax
        mov bx, [es:46Ch]
.w:     mov ah, 1
        int 16h
        jz .nk
        xor ah, ah
        int 16h
        cmp al, 27
        je .end
.nk:    mov ax, [es:46Ch]
        sub ax, bx
        cmp ax, 5
        jb .w
        mov ax, 5642h
        mov bx, 1
        call vmapi
        add [clips], dx
        mov [resync], si
        mov ax, cx                      ; peak -> percent
        mov bx, 100
        mul bx
        mov bx, 32768
        div bx
        push ax
        mov dl, 13
        mov ah, 2
        int 21h
        pop ax
        push ax
        mov cx, 3                       ; "100% "
        call pnum3
        mov dx, msg_pct
        mov ah, 9
        int 21h
        pop ax
        shr ax, 1                       ; bar: 50 columns
        mov cx, 50
.bar:   mov dl, '#'
        or ax, ax
        jnz .b1
        mov dl, '.'
        jmp .b2
.b1:    dec ax
.b2:    push ax
        mov ah, 2
        int 21h
        pop ax
        loop .bar
        dec word [left]
        jnz .loop
.end:   mov dx, msg_clip
        mov ah, 9
        int 21h
        mov ax, [clips]
        call pnum
        mov dx, msg_rs
        mov ah, 9
        int 21h
        mov ax, [resync]
        call pnum
        mov dx, crlf
        mov ah, 9
        int 21h
        mov ax, 4C00h
        int 21h

pnum3:  push ax                         ; AX right-aligned in 3 columns
        cmp ax, 100
        jae .n
        mov dl, ' '
        mov ah, 2
        int 21h
        pop ax
        push ax
        cmp ax, 10
        jae .n
        mov dl, ' '
        mov ah, 2
        int 21h
.n:     pop ax
pnum:   xor cx, cx                      ; AX in decimal
        mov bx, 10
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
        ret

left    dw 0
clips   dw 0
resync  dw 0
MAXOUT  equ 24
cur     dw 0
count   dw 0
sel     dw 0                            ; the menu's bar
status  dw 0
attr    dw 0                            ; the box's colors, the bar's
curpos  dw 0
curshape dw 0
page    db 0
left_   db 0
top     db 0
high_   db 0
msg_title db ' Sound output $'
msg_empty db '$'
msg_help db 'Press a number to switch (or Up/Down and Enter). Esc closes.$'
msg_wait db 'Switching ...$'
msg_bad db 'That output would not start.$'
kinds   db 0, 'speaker', 0, 1, 'hda', 0, 2, 'hdmi', 0, 3, 'ac97', 0, 4, 'sb', 0, 5, 'usb', 0, 0FFh
msg_ohead db 'Sound outputs (* playing; VMSB OUT n switches)', 13, 10, '$'
msg_ozero db 'No sound outputs (audio=off?)', 13, 10, '$'
msg_onone db 'VMSB: no such sound output (VMSB OUT lists them)', 13, 10, '$'
msg_ofail db 'VMSB: that output would not start', 13, 10, '$'
msg_old db 'VMSB: this vmdos is too old for VMSB OUT', 13, 10, '$'
msg_ousage db 'usage: VMSB OUT [n | HDMI | HDA | USB | AC97 | SB | SPEAKER]', 13, 10, '$'
pro     db 'Sound Blaster Pro 2.0 (DSP 3.02)', 13, 10
        db 'SET BLASTER=A220 I5 D1 T4 P330', 13, 10, '$'
sb16    db 'Sound Blaster 16 (DSP 4.05)', 13, 10
        db 'SET BLASTER=A220 I5 D1 H5 P330 T6', 13, 10, '$'
msg_novm db 'VMSB: not running under vmdos', 13, 10, '$'
msg_nomic db 'No microphone (a USB one, or HD Audio', 39, 's while it plays through its analog output; VMMIC lists them)', 13, 10, '$'
msg_boost db 'Mic boost $'
msg_db  db ' dB', 13, 10, '$'
src_jack db 'Mic jack. Talk; Esc stops.', 13, 10, '$'
src_int db 'Internal mic. Talk; Esc stops.', 13, 10, '$'
src_line db 'Line in. Talk; Esc stops.', 13, 10, '$'
src_usb db 'USB mic. Talk; Esc stops.', 13, 10, '$'
msg_pct db '% $'
msg_clip db 13, 10, 'clipped samples: $'
msg_rs  db '   resyncs: $'
crlf    db 13, 10, '$'

%include "vmapi.inc"

        section .bss
names   resb MAXOUT * 64
line    resb 72
saved   resw BOXW * (MAXOUT + 5)
