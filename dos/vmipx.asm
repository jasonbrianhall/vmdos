; VMIPX.COM: an IPX driver (the Novell IPX API: INT 2Fh AX=7A00h entry
; point and INT 7Ah) on top of a packet driver -- VMPKT.COM under vmdos,
; or any other on a real PC. Network 00000000h, the card's MAC as the
; node, so DOS games find each other on the LAN. It takes IPX in all four
; Ethernet framings (Ethernet II 8137h, Novell raw 802.3, 802.2, SNAP) and
; sends Ethernet II until it hears IPX only in another framing (as from
; NetWare ODI drivers, raw 802.3 by default), then sends in that.
;   VMIPX          load (finds the packet driver on 60h-80h)
;   VMIPX 0x61     use the packet driver on that vector
;   VMIPX 802.3    always send in that framing (also 802.2, SNAP, II)
; IPX only (no SPX); one network, no routers: a packet's immediate
; address is its destination node. Sockets, listen ECBs with
; scatter/gather fragments, ESRs (at interrupt time, as Novell's), IPX
; and AES timed events, cancel, interval marker.
;
; Loaded before Windows 3.x, this one VMIPX is in every DOS box, but a game's
; ECBs, buffers and ESRs are only in the game's own: in another box their
; addresses are something else's memory, and packets and timer ticks come in
; whichever box runs just then. So sockets, events and finished sends know
; their box (0: no Windows, or from before it). A packet for another box waits
; in the pool while Windows switches there (INT 2Fh AX=1685h, vm_call); ticks
; come in every box, and each looks after its own.
        cpu 286
        org 100h
        jmp install

MAXS    equ 32                          ; open sockets
S_SOCK  equ 0                           ; word, network order (0: free)
S_HEAD  equ 2                           ; dword: first listening ECB
S_VM    equ 6                           ; word: its DOS box
S_SIZE  equ 8
MAXE    equ 32                          ; timed events waiting
MAXD    equ 32                          ; send completions waiting for their ESR
D_VM    equ 4                           ; both: dword ECB, word box
D_SIZE  equ 6

; received packets
POOL    equ 4
RXMAX   equ 1514
P_ST    equ 0                           ; byte: 0 free, 1 being filled, 2 waits for its box, 3 on its way
P_CC    equ 1
P_VM    equ 2
P_SEQ   equ 4                           ; which came first
P_LEN   equ 6                           ; the frame
P_IPX   equ 8                           ; the IPX header in it, its length
P_ILEN  equ 10
P_DATA  equ 12
P_SIZE  equ P_DATA + RXMAX

; the ECB
E_LINK  equ 0
E_ESR   equ 4
E_INUSE equ 8
E_CC    equ 9
E_SOCK  equ 10
E_WORK  equ 12                          ; IPX workspace: event ticks (word), kind (byte)
E_IMM   equ 28
E_FRAGN equ 34
E_FRAG  equ 36

; frame on the stack after push ds / push es / pusha / mov bp, sp
F_DI    equ 0
F_SI    equ 2
F_BX    equ 8
F_DX    equ 10
F_CX    equ 12
F_AX    equ 14
F_ES    equ 16
F_DS    equ 18
L_VM    equ -2                          ; the box calling
L_CRIT  equ -4                          ; in Windows' critical section

; ---------------- resident ----------------
far_entry:                              ; what INT 2Fh AX=7A00h hands out
        call ipx_main
        retf
int7a_entry:
        call ipx_main
        iret

int2f_entry:
        cmp ax, 7A00h
        jne .chain
        mov al, 0FFh
        push cs
        pop es
        mov di, far_entry
        iret
.chain: jmp far [cs:old2f]

ipx_main:
        pushf
        cli
        push ds
        push es
        pusha
        mov bp, sp
        cld
        mov ax, cs
        mov ds, ax
        push 0                          ; L_VM
        push 0                          ; L_CRIT
        mov bx, [bp + F_BX]
        cmp bx, 1Bh
        ja .bad
        cmp bx, 8                       ; those that deal with ECBs
        jae .do
        call now_vm
        mov [bp + L_VM], ax
        or ax, ax
        jz .do
        mov byte [had_win], 1
        mov byte [bp + L_CRIT], 1       ; one box at a time at the tables, tx_ipx
        mov ax, 1681h
        call win2f
.do:    shl bx, 1
        call [cs:ftab + bx]
        cmp byte [bp + L_CRIT], 0
        je .out
        mov ax, 1682h
        call win2f
        jmp .out
.bad:   mov byte [bp + F_AX], 0FFh
.out:   mov sp, bp
        popa
        pop es
        pop ds
        popf
        ret

ftab:   dw f_open, f_close, f_target, f_send, f_listen, f_sched, f_cancel, f_aes
        dw f_marker, f_addr, f_nop, f_nop, f_none, f_none, f_none, f_none
        dw f_nospx, f_none, f_none, f_none, f_none, f_none, f_none, f_none
        dw f_none, f_none, f_maxsize, f_maxsize

win2f:  pusha
        push ds
        push es
        int 2Fh
        pop es
        pop ds
        popa
        ret

; AX = the DOS box this is, 0: no Windows. Windows' programs went with it.
now_vm: pusha
        push ds
        push es
        xor bx, bx
        mov ax, 1683h
        int 2Fh
        pop es
        pop ds
        mov bp, sp
        mov [bp + F_AX], bx
        or bx, bx
        jnz .x
        cmp byte [had_win], 0
        je .x
        mov byte [had_win], 0
        mov ax, 0FFFFh
        call purge
.x:     popa
        ret

; The same for the IRQs: not asked until a program in Windows has used IPX
irq_vm: xor ax, ax
        cmp byte [had_win], 0
        jne now_vm
        ret

; Forget what box AX (FFFFh: any) had. Its memory isn't there to be told.
purge:  pusha
        mov bx, sockets
        mov cx, MAXS
.s:     mov dx, [bx + S_VM]
        call .its
        jne .sn
        mov word [bx + S_SOCK], 0
        mov word [bx + S_HEAD], 0
        mov word [bx + S_HEAD + 2], 0
.sn:    add bx, S_SIZE
        loop .s
        mov bx, events                  ; and done_q, behind it
        mov cx, MAXE + MAXD
.e:     mov dx, [bx + D_VM]
        call .its
        jne .en
        mov word [bx], 0
        mov word [bx + 2], 0
.en:    add bx, D_SIZE
        loop .e
        mov bx, pool
        mov cx, POOL
.p:     mov dx, [bx + P_VM]
        call .its
        jne .pn
        cmp byte [bx + P_ST], 2
        jb .pn
        mov byte [bx + P_ST], 0
.pn:    add bx, P_SIZE
        loop .p
        popa
        ret
.its:   or dx, dx                       ; ZF: DX is that box
        jz .no
        cmp ax, 0FFFFh
        je .y
        cmp dx, ax
.y:     ret
.no:    cmp dx, 1                       ; NZ
        ret

; Have Windows call CS:DI in box AX, when it has interrupts on (CX = 1) or
; at once (0). CF: there's no such box any more; it's forgotten.
ask_vm: pusha
        push ds
        push es
        push cs
        pop es
        mov bx, ax
        push ax
        xor dx, dx
        mov si, 1000h                   ; High_Pri_Device_Boost
        mov ax, 1685h
        int 2Fh
        pop ax
        pop es
        pop ds
        jnc .x
        call purge
        stc
.x:     popa
        ret
vm_nop: iret

f_nop:  ret
f_none: mov byte [bp + F_AX], 0FFh
        ret
f_nospx:
        mov byte [bp + F_AX], 0         ; SPX not installed
        ret
f_maxsize:
        mov word [bp + F_AX], 1500 - 30 + 30
        mov word [bp + F_CX], 0
        ret

; DX = socket (network order) -> SI = its entry (CF: not open)
find_sock:
        mov si, sockets
        mov cx, MAXS
.l:     cmp [si + S_SOCK], dx
        je .y
        add si, S_SIZE
        loop .l
        stc
        ret
.y:     clc
        ret

; BX=0 open socket: AL longevity, DX socket (0: any) -> AL 0 / FFh open already / FEh full, DX
f_open: mov dx, [bp + F_DX]
        or dx, dx
        jnz .given
.dyn:   mov ax, [next_dyn]              ; dynamic: 4000h-7FFFh
        inc ax
        and ax, 3FFFh
        or ax, 4000h
        mov [next_dyn], ax
        xchg al, ah                     ; to network order
        mov dx, ax
        call find_sock
        jnc .dyn
        jmp .take
.given: call find_sock
        jc .take
        mov ax, [si + S_VM]             ; open in another box: is that still there?
        or ax, ax
        jz .open
        cmp ax, [bp + L_VM]
        je .open
        xor cx, cx
        mov di, vm_nop
        call ask_vm
        jc .take
.open:  mov byte [bp + F_AX], 0FFh
        ret
.take:  push dx
        xor dx, dx
        call find_sock                  ; a free entry
        pop dx
        jnc .ok
        mov byte [bp + F_AX], 0FEh
        ret
.ok:    mov word [si + S_HEAD], 0
        mov word [si + S_HEAD + 2], 0
        mov ax, [bp + L_VM]
        mov [si + S_VM], ax
        mov [si + S_SOCK], dx
        mov [bp + F_DX], dx
        mov byte [bp + F_AX], 0
        ret

; BX=1 close socket DX: its listening ECBs are canceled
f_close:
        mov dx, [bp + F_DX]
        or dx, dx
        jz .x
        call find_sock
        jc .x
        mov ax, [bp + L_VM]
        cmp [si + S_VM], ax
        jne .x
        les di, [si + S_HEAD]
.c:     mov ax, es
        or ax, di
        jz .free
        mov byte [es:di + E_INUSE], 0
        mov byte [es:di + E_CC], 0FCh
        les di, [es:di + E_LINK]
        jmp .c
.free:  mov word [si + S_SOCK], 0
        ; and its IPX events
        mov bx, events
        mov cx, MAXE
.e:     mov ax, [bp + L_VM]
        cmp [bx + D_VM], ax
        jne .en
        les di, [bx]
        mov ax, es
        or ax, di
        jz .en
        cmp [es:di + E_SOCK], dx
        jne .en
        cmp byte [es:di + E_WORK + 2], 0FFh
        jne .en
        mov byte [es:di + E_INUSE], 0
        mov byte [es:di + E_CC], 0FCh
        mov word [bx], 0
        mov word [bx + 2], 0
.en:    add bx, D_SIZE
        loop .e
.x:     ret

; BX=2 get local target: ES:SI address (net, node, socket) -> ES:DI immediate address, CX ticks
f_target:
        push ds
        mov ds, [bp + F_ES]
        mov si, [bp + F_SI]
        add si, 4
        mov es, [bp + F_ES]
        mov di, [bp + F_DI]
        movsw
        movsw
        movsw
        pop ds
        mov word [bp + F_CX], 1
        mov byte [bp + F_AX], 0
        ret

; BX=3 send: ES:SI = ECB -> AL 0 (the result is in the ECB; Novell's IPX
; clears AL and Doom's IPXSETUP fails on anything else)
f_send: mov byte [bp + F_AX], 0
        mov di, [bp + F_SI]
        mov es, [bp + F_ES]
        mov byte [es:di + E_INUSE], 0FFh
        ; the fragments, to tx_ipx
        mov cx, [es:di + E_FRAGN]
        lea bx, [di + E_FRAG]
        mov dx, 0                       ; bytes so far
        jcxz .bad
.frag:  push cx
        mov cx, [es:bx + 4]
        mov ax, dx
        add ax, cx
        jc .big
        cmp ax, 1492
        ja .big
        push ds
        push es
        push di
        lds si, [es:bx]
        push cs
        pop es
        mov di, tx_ipx
        add di, dx
        rep movsb
        pop di
        pop es
        pop ds
        mov dx, ax
        add bx, 6
        pop cx
        loop .frag
        jmp .built
.big:   pop cx
.bad:   mov al, 0FDh                    ; malformed
        jmp .done
.built: cmp dx, 30
        jb .bad
        ; the IPX header: checksum, length, transport control, the source address
        mov word [tx_ipx + 0], 0FFFFh
        mov ax, dx
        xchg al, ah
        mov [tx_ipx + 2], ax
        mov byte [tx_ipx + 4], 0
        mov ax, [net]
        mov [tx_ipx + 18], ax
        mov ax, [net + 2]
        mov [tx_ipx + 20], ax
        call get_node
        mov ax, [node]
        mov [tx_ipx + 22], ax
        mov ax, [node + 2]
        mov [tx_ipx + 24], ax
        mov ax, [node + 4]
        mov [tx_ipx + 26], ax
        mov ax, [es:di + E_SOCK]
        mov [tx_ipx + 28], ax
        ; the link header in front of it -> SI
        mov si, tx_ipx
        mov al, [tx_fmt]
        cmp al, 2
        je .llc
        cmp al, 3
        je .snap
        sub si, 2
        mov ax, 3781h                   ; Ethernet II: 8137h
        cmp byte [tx_fmt], 0
        je .tl
        mov ax, dx                      ; raw 802.3: the length
        xchg al, ah
.tl:    mov [si], ax
        jmp .macs
.llc:   sub si, 3                       ; 802.2: DSAP, SSAP E0h, UI
        mov word [si], 0E0E0h
        mov byte [si + 2], 3
        jmp .len
.snap:  sub si, 8                       ; SNAP: AA AA 03, 00 00 00, 8137h
        mov word [si], 0AAAAh
        mov word [si + 2], 0003h
        mov word [si + 4], 0
        mov word [si + 6], 3781h
.len:   mov ax, tx_ipx
        sub ax, si
        add ax, dx
        xchg al, ah
        sub si, 2
        mov [si], ax
.macs:  sub si, 12
        push si
        push ds
        mov ax, cs
        mov es, ax
        mov di, si
        mov si, [bp + F_SI]
        mov ds, [bp + F_ES]
        add si, E_IMM
        movsw                           ; destination: the immediate address
        movsw
        movsw
        pop ds
        mov si, mac
        movsw                           ; source
        movsw
        movsw
        pop si
        mov cx, tx_ipx                  ; the frame's length
        add cx, dx
        sub cx, si
        cmp cx, 60
        jae .send
        mov di, si
        add di, cx
        neg cx
        add cx, 60
        xor al, al
        rep stosb
        mov cx, 60
.send:  mov ah, 4
        int 60h                         ; patched to the packet driver's vector
pkt_int1 equ $ - 1
        mov al, 0
        jnc .done
        mov al, 0FFh                    ; hardware failure
.done:  mov es, [bp + F_ES]
        mov di, [bp + F_SI]
        mov [es:di + E_CC], al
        mov byte [es:di + E_INUSE], 0
        mov ax, [es:di + E_ESR]
        or ax, [es:di + E_ESR + 2]
        jz .x
        ; its ESR runs from the timer, not inside this call
        mov bx, [done_tail]
        mov ax, bx
        add ax, D_SIZE
        cmp ax, done_end
        jb .w
        mov ax, done_q
.w:     cmp ax, [done_head]
        je .x                           ; full: no ESR
        mov cx, [bp + L_VM]
        mov [bx + D_VM], cx
        mov [bx], di
        mov [bx + 2], es
        mov [done_tail], ax
.x:     ret

; BX=4 listen: ES:SI = ECB -> AL 0 / FFh socket not open
f_listen:
        mov es, [bp + F_ES]
        mov di, [bp + F_SI]
        mov dx, [es:di + E_SOCK]
        call find_sock
        jc .not
        mov ax, [bp + L_VM]
        cmp [si + S_VM], ax
        je .open
.not:   mov byte [es:di + E_INUSE], 0
        mov byte [es:di + E_CC], 0FFh
        mov byte [bp + F_AX], 0FFh
        ret
.open:  mov byte [es:di + E_INUSE], 0FEh
        mov word [es:di + E_LINK], 0
        mov word [es:di + E_LINK + 2], 0
        ; append to the socket's list
        lea bx, [si + S_HEAD]
        push ds
.walk:  mov ax, [bx]
        or ax, [bx + 2]
        jz .put
        lds bx, [bx]                    ; DS:BX = that ECB (its link is at 0)
        jmp .walk
.put:   mov [bx], di
        mov [bx + 2], es
        pop ds
        mov byte [bp + F_AX], 0
        ret

; BX=5 IPX event, BX=7 AES event: AX ticks, ES:SI = ECB
f_sched:
        mov dl, 0FFh
        jmp sched
f_aes:  mov dl, 0
sched:  mov es, [bp + F_ES]
        mov di, [bp + F_SI]
        mov ax, [bp + F_AX]
        or ax, ax
        jnz .t
        inc ax
.t:     mov [es:di + E_WORK], ax
        mov [es:di + E_WORK + 2], dl
        mov byte [es:di + E_INUSE], 0FDh
        mov bx, events
        mov cx, MAXE
.f:     mov ax, [bx]
        or ax, [bx + 2]
        jz .put
        add bx, D_SIZE
        loop .f
        mov byte [es:di + E_INUSE], 0   ; no room: done at once
        ret
.put:   mov ax, [bp + L_VM]
        mov [bx + D_VM], ax
        mov [bx], di
        mov [bx + 2], es
        ret

; BX=6 cancel: ES:SI = ECB -> AL 0 / F9h can't / FFh not in use
f_cancel:
        mov es, [bp + F_ES]
        mov di, [bp + F_SI]
        cmp byte [es:di + E_INUSE], 0
        jne .busy
        mov byte [bp + F_AX], 0FFh
        ret
.busy:  ; a timed event?
        mov bx, events
        mov cx, MAXE
.e:     cmp [bx], di
        jne .en
        mov ax, es
        cmp [bx + 2], ax
        jne .en
        mov ax, [bp + L_VM]
        cmp [bx + D_VM], ax
        jne .en
        mov word [bx], 0
        mov word [bx + 2], 0
        jmp .gone
.en:    add bx, D_SIZE
        loop .e
        ; listening on a socket?
        mov si, sockets
        mov cx, MAXS
.s:     cmp word [si + S_SOCK], 0
        je .sn
        mov ax, [bp + L_VM]
        cmp [si + S_VM], ax
        jne .sn
        lea bx, [si + S_HEAD]
        push ds
.walk:  mov ax, [bx]
        or ax, [bx + 2]
        jz .wend
        mov ax, [bx]
        cmp ax, di
        jne .wn
        mov ax, [bx + 2]
        mov dx, es
        cmp ax, dx
        jne .wn
        mov ax, [es:di + E_LINK]        ; unlink
        mov [bx], ax
        mov ax, [es:di + E_LINK + 2]
        mov [bx + 2], ax
        pop ds
        jmp .gone
.wn:    lds bx, [bx]
        jmp .walk
.wend:  pop ds
.sn:    add si, S_SIZE
        loop .s
        mov byte [bp + F_AX], 0F9h      ; a send under way
        ret
.gone:  mov byte [es:di + E_INUSE], 0
        mov byte [es:di + E_CC], 0FCh
        mov byte [bp + F_AX], 0
        ret

; BX=8 interval marker: AX = the BIOS tick count
f_marker:
        push ds
        mov ax, 40h
        mov ds, ax
        mov ax, [6Ch]
        pop ds
        mov [bp + F_AX], ax
        ret

; BX=9 internetwork address: ES:SI <- network (4), node (6)
f_addr: call get_node
        mov es, [bp + F_ES]
        mov di, [bp + F_SI]
        mov si, net
        mov cx, 5
        rep movsw
        ret

; The IPX node: the MAC, unless vmdos's IPXNET has registered this PC with
; a DOSBox server under another node (INT 2Fh AX=564Eh BL=10); then that,
; so games that put their own address in their packets get answers.
get_node:
        push ax
        push bx
        push di
        push es
        mov ax, 564Eh
        mov bl, 10
        push cs
        pop es
        mov di, node
        call vmapi
        pop es
        pop di
        pop bx
        pop ax
        ret

%include "vmapi.inc"

; ---- the packet driver's receiver ----
receiver:
        or ax, ax
        jnz .full
        cmp cx, RXMAX
        ja .none
        push ds
        push si
        push cs
        pop ds
        mov si, pool
        xor di, di                      ; the packet waiting longest
.f:     cmp byte [si + P_ST], 0
        je .got
        cmp byte [si + P_ST], 2
        jne .n
        or di, di
        jz .old
        mov ax, [si + P_SEQ]
        sub ax, [di + P_SEQ]
        jns .n
.old:   mov di, si
.n:     add si, P_SIZE
        cmp si, pool_end
        jb .f
        mov si, di                      ; none free: its box doesn't come for it
        or si, si
        jz .no
.got:   mov byte [si + P_ST], 1
        mov [si + P_LEN], cx
        lea di, [si + P_DATA]
        push cs
        pop es
        pop si
        pop ds
        retf
.no:    pop si
        pop ds
.none:  xor di, di
        mov es, di
        retf
.full:  push ds
        push es
        pusha
        mov ax, cs
        mov ds, ax
        cld
        lea bp, [si - P_DATA]           ; (DS:SI: the buffer it got)
        call got_frame
        popa
        pop es
        pop ds
        retf

; BP = a packet from the pool: to its socket's box, or where it waits for it
got_frame:
        call parse
        jnc .ipx
.free:  mov byte [ds:bp + P_ST], 0
        ret
.ipx:   mov si, [ds:bp + P_IPX]
        mov dx, [si + 16]
        call find_sock
        jc .free
        mov bx, [si + S_VM]
        or bx, bx
        jz .now                         ; from before Windows: in every box
        call irq_vm
        or ax, ax
        jz .free
        mov [ds:bp + P_VM], bx
        cmp ax, bx
        je .here
        mov ax, [rx_seq]
        inc word [rx_seq]
        mov [ds:bp + P_SEQ], ax
        mov byte [ds:bp + P_ST], 2
        mov ax, bx
        mov cx, 1
        mov di, vm_call
        jmp ask_vm
.here:  push bp
        call drain                      ; what came before it
        pop bp
.now:   jmp deliver

; Windows calls this in the box asked for.
vm_call:
        push ds
        push es
        pusha
        push cs
        pop ds
        cld
        cli
        call now_vm
        call drain
        popa
        pop es
        pop ds
        iret

; The packets waiting for box AX, which this is, oldest first
drain:  or ax, ax
        jz .x
.again: xor bp, bp
        mov si, pool
.f:     cmp byte [si + P_ST], 2
        jne .n
        cmp [si + P_VM], ax
        jne .n
        or bp, bp
        jz .old
        mov dx, [si + P_SEQ]
        sub dx, [ds:bp + P_SEQ]
        jns .n
.old:   mov bp, si
.n:     add si, P_SIZE
        cmp si, pool_end
        jb .f
        or bp, bp
        jz .x
        push ax
        call deliver
        pop ax
        jmp .again
.x:     ret

; BP = a packet: P_IPX, P_ILEN; CF: it isn't IPX for us
parse:  mov cx, [ds:bp + P_LEN]
        cmp cx, 14 + 30
        jb .no
        lea si, [bp + P_DATA + 14]
        mov ax, [si - 2]
        xchg al, ah
        mov bl, 0
        cmp ax, 8137h                   ; Ethernet II
        je .ipx
        cmp ax, 1500
        ja .no
        add ax, 14                      ; 802.3: the frame without padding
        cmp ax, cx
        ja .no
        mov cx, ax
        mov bl, 1
        cmp word [si], 0FFFFh           ; raw 802.3: IPX's checksum right away
        je .ipx
        mov bl, 2
        cmp word [si], 0E0E0h           ; 802.2
        jne .snap
        cmp byte [si + 2], 3
        jne .no
        add si, 3
        jmp .ipx
.no:    stc
        ret
.snap:  mov bl, 3
        cmp word [si], 0AAAAh
        jne .no
        cmp word [si + 2], 0003h
        jne .no
        cmp word [si + 4], 0
        jne .no
        cmp word [si + 6], 3781h
        jne .no
        add si, 8
.ipx:   mov [ds:bp + P_IPX], si
        lea ax, [bp + P_DATA]           ; CX = bytes from the IPX header on
        add cx, ax
        sub cx, si
        mov ax, [si + 2]                ; the IPX length
        xchg al, ah
        cmp ax, 30
        jb .no
        cmp ax, cx
        ja .no
        mov [ds:bp + P_ILEN], ax
        ; for this node, this MAC (or everyone)?
        mov dx, si
        add si, 10
        mov di, node
        push cs
        pop es
        mov cx, 3
        repe cmpsw
        je .mine
        mov si, dx
        add si, 10
        mov di, mac
        mov cx, 3
        repe cmpsw
        je .mine
        mov si, dx
        cmp word [si + 10], 0FFFFh
        jne .no
        cmp word [si + 12], 0FFFFh
        jne .no
        cmp word [si + 14], 0FFFFh
        jne .no
.mine:  ; the framing to send in: Ethernet II, unless IPX only comes in another
        cmp bl, 0
        jne .other
        mov byte [seen_ii], 1
        jmp .yes
.other: cmp byte [fmt_fixed], 0
        jne .yes
        cmp byte [seen_ii], 0
        jne .yes
        mov [tx_fmt], bl
.yes:   clc
        ret

; BP = a packet, in its box: to the first ECB listening on its socket. Its
; place in the pool is free then.
deliver:
        mov byte [ds:bp + P_ST], 3
        mov si, [ds:bp + P_IPX]
        mov dx, [si + 16]
        call find_sock                  ; (it may have been closed since)
        jc .drop
        mov ax, [si + S_VM]
        or ax, ax
        jz .its
        cmp ax, [ds:bp + P_VM]
        jne .drop
.its:   les di, [si + S_HEAD]
        mov ax, es
        or ax, di
        jnz .ecb
.drop:  mov byte [ds:bp + P_ST], 0
        ret
.ecb:   mov ax, [es:di + E_LINK]        ; take it off the list
        mov [si + S_HEAD], ax
        mov ax, [es:di + E_LINK + 2]
        mov [si + S_HEAD + 2], ax
        ; the sender's MAC
        mov ax, [ds:bp + P_DATA + 6]
        mov [es:di + E_IMM], ax
        mov ax, [ds:bp + P_DATA + 8]
        mov [es:di + E_IMM + 2], ax
        mov ax, [ds:bp + P_DATA + 10]
        mov [es:di + E_IMM + 4], ax
        ; scatter into the fragments
        mov dx, [ds:bp + P_ILEN]        ; left to copy
        mov si, [ds:bp + P_IPX]
        mov cx, [es:di + E_FRAGN]
        lea bx, [di + E_FRAG]
        mov byte [ds:bp + P_CC], 0
        jcxz .over
.frag:  or dx, dx
        jz .copied
        push cx
        push di
        push es
        mov cx, [es:bx + 4]
        cmp cx, dx
        jbe .n
        mov cx, dx
.n:     sub dx, cx
        les di, [es:bx]
        rep movsb
        pop es
        pop di
        pop cx
        add bx, 6
        loop .frag
        or dx, dx
        jz .copied
.over:  mov byte [ds:bp + P_CC], 0FDh   ; it didn't fit
.copied:
        mov al, [ds:bp + P_CC]
        mov byte [ds:bp + P_ST], 0
        mov [es:di + E_CC], al
        mov byte [es:di + E_INUSE], 0
        mov al, 0FFh
        jmp run_esr

; ES:DI = ECB, AL = FFh (IPX) / 0 (AES): call its ESR, if it has one
run_esr:
        mov dx, [es:di + E_ESR]
        or dx, [es:di + E_ESR + 2]
        jz .x
        push ds
        push es
        push bp
        push di
        mov si, di
        cli
        push cs                         ; it returns to .back
        push .back
        push word [es:di + E_ESR + 2]
        push word [es:di + E_ESR]
        retf
.back:  cli
        pop di
        pop bp
        pop es
        pop ds
        cld
.x:     ret

; ---- the timer: timed events, ESRs of finished sends ----
int8_entry:
        pushf
        call far [cs:old8]
        push ds
        push es
        pusha
        mov ax, cs
        mov ds, ax
        cmp byte [t_busy], 0
        je .go
        cmp byte [had_win], 0
        je .out
        inc byte [t_stuck]              ; a DOS box closed in the middle of it?
        jnz .out
.go:    mov byte [t_busy], 1
        mov byte [t_stuck], 0
        mov [t_ss], ss
        mov [t_sp], sp
        mov ss, ax
        mov sp, t_stack_top
        cld
        call irq_vm
        mov bp, ax                      ; this box: its events, its sends
        ; timed events
        mov bx, events
        mov cx, MAXE
.e:     les di, [bx]
        mov ax, es
        or ax, di
        jz .en
        mov ax, [bx + D_VM]
        or ax, ax
        jz .mine
        cmp ax, bp
        jne .en
.mine:  dec word [es:di + E_WORK]
        jnz .en
        mov word [bx], 0
        mov word [bx + 2], 0
        mov byte [es:di + E_CC], 0
        mov byte [es:di + E_INUSE], 0
        mov al, [es:di + E_WORK + 2]
        push bx
        push cx
        call run_esr
        pop cx
        pop bx
        mov ax, cs
        mov ds, ax
.en:    add bx, D_SIZE
        loop .e
        ; finished sends
.d:     mov bx, [done_head]
.d1:    cmp bx, [done_tail]
        je .dd
        les di, [bx]
        mov ax, es
        or ax, di
        jz .dn                          ; done, but one before it wasn't
        mov ax, [bx + D_VM]
        or ax, ax
        jz .dmine
        cmp ax, bp
        jne .dn
.dmine: mov word [bx], 0
        mov word [bx + 2], 0
        push bx
        mov al, 0FFh
        call run_esr
        mov ax, cs
        mov ds, ax
        pop bx
.dn:    mov si, bx
        add bx, D_SIZE
        cmp bx, done_end
        jb .w
        mov bx, done_q
.w:     cmp si, [done_head]
        jne .d1
        mov ax, [si]
        or ax, [si + 2]
        jnz .d1
        mov [done_head], bx
        jmp .d1
.dd:    cli
        mov ss, [t_ss]
        mov sp, [t_sp]
        mov byte [t_busy], 0
.out:   popa
        pop es
        pop ds
        iret

old2f:      dd 0
old7a:      dd 0
old8:       dd 0
net:        dd 0                        ; network 00000000h
node:       times 6 db 0                ; (follows net: GetInternetworkAddress copies both)
mac:        times 6 db 0                ; the card's, as frames go out
next_dyn:   dw 3FFFh
handle:     dw 0
had_win:    db 0                        ; a program in Windows has used IPX
t_stuck:    db 0
rx_seq:     dw 0
t_busy:     db 0
t_ss:       dw 0
t_sp:       dw 0
done_head:  dw done_q
done_tail:  dw done_q
events:     times MAXE * D_SIZE db 0
done_q:     times MAXD * D_SIZE db 0    ; (behind events: purge)
done_end:
sockets:    times MAXS * S_SIZE db 0
tx_fmt:     db 0                        ; 0 Ethernet II, 1 raw 802.3, 2 802.2, 3 SNAP
fmt_fixed:  db 0
seen_ii:    db 0
txbuf:      times 22 db 0               ; the link header goes in front of
tx_ipx:     times 1500 db 0             ; the IPX packet
pool:       times POOL * P_SIZE db 0
pool_end:
            align 2
            times 1024 db 0
t_stack_top:
resident_end:

; ---------------- install ----------------
install:
        mov ax, 7A00h                   ; an IPX driver already?
        int 2Fh
        cmp al, 0FFh
        jne .noipx
        mov dx, msg_already
        jmp fail
.noipx: mov si, 81h
.arg:   call skipsp
        cmp byte [si], 13
        je .args
        mov di, kw_8023
        mov bl, 1
        call keyword
        je .fmt
        mov di, kw_8022
        mov bl, 2
        call keyword
        je .fmt
        mov di, kw_snap
        mov bl, 3
        call keyword
        je .fmt
        mov di, kw_ii
        mov bl, 0
        call keyword
        je .fmt
        call hexnum
        jc usage
        dec si
        mov [want_vec], al
        jmp .arg
.fmt:   mov [tx_fmt], bl
        mov byte [fmt_fixed], 1
        jmp .arg
.args:  mov al, [want_vec]
        or al, al
        jz .scan
        call has_sig
        jnc .nopkt
        jmp .have
.scan:  mov al, 60h                     ; the first packet driver on 60h-80h
.s:     call has_sig
        jc .have
        inc al
        cmp al, 80h
        jbe .s
.nopkt: mov dx, msg_nopkt
        jmp fail
.have:  mov [pkt_int1], al
        mov [pkt_int2], al
        mov [pkt_int3], al
        mov [pkt_int4], al
        mov [pkt_vec], al

        mov ax, 0201h                   ; access_type: class 1, IPX's EtherType
        mov bx, 0FFFFh
        xor dl, dl
        mov si, ipx_type
        mov cx, 2
        push cs
        pop es
        mov di, receiver
        int 60h
pkt_int2 equ $ - 1
        jnc .acc
        mov dx, msg_type
        jmp fail
.acc:   mov [handle], ax
        mov ax, 0201h                   ; and everything else, for IPX in 802.3 frames
        mov bx, 0FFFFh                  ; (if nobody has asked for that)
        xor dl, dl
        mov si, ipx_type
        xor cx, cx
        push cs
        pop es
        mov di, receiver
        int 60h
pkt_int4 equ $ - 1
        mov ax, [handle]
        mov bx, ax
        mov ah, 6                       ; get_address
        push cs
        pop es
        mov di, mac
        mov cx, 6
        int 60h
pkt_int3 equ $ - 1
        jnc .addr
        mov dx, msg_addr
        jmp fail

.addr:  mov si, mac                     ; the node: the MAC (or IPXNET's)
        mov di, node
        movsw
        movsw
        movsw
        call get_node
        mov ax, 352Fh
        int 21h
        mov [old2f], bx
        mov [old2f + 2], es
        mov ax, 357Ah
        int 21h
        mov [old7a], bx
        mov [old7a + 2], es
        mov ax, 3508h
        int 21h
        mov [old8], bx
        mov [old8 + 2], es
        mov ax, 252Fh
        mov dx, int2f_entry
        int 21h
        mov ax, 257Ah
        mov dx, int7a_entry
        int 21h
        mov ax, 2508h
        mov dx, int8_entry
        int 21h

        mov dx, msg_ok1
        call puts
        mov al, [pkt_vec]
        call puthex2
        mov dx, msg_ok2
        call puts
        mov bl, [tx_fmt]
        xor bh, bh
        shl bx, 1
        mov dx, [fmt_names + bx]
        call puts
        cmp byte [fmt_fixed], 0
        jne .fixed
        mov dx, msg_auto
        call puts
.fixed: mov dx, msg_ok3
        call puts
        mov si, node
        mov cx, 6
.mac:   lodsb
        call puthex2
        loop .mac
        mov dx, msg_crlf
        call puts

        mov es, [2Ch]                   ; free the environment
        mov ah, 49h
        int 21h
        mov dx, (resident_end - $$ + 100h + 15) / 16
        mov ax, 3100h
        int 21h

usage:  mov dx, msg_usage
fail:   call puts
        mov ax, 4C01h
        int 21h

; AL = vector: CF if a packet driver is there
has_sig:
        push ax
        push bx
        push es
        mov ah, 35h
        int 21h
        lea di, [bx + 3]
        mov si, sig
        mov cx, 8
        repe cmpsb
        pop es
        pop bx
        pop ax
        je .yes
        clc
        ret
.yes:   stc
        ret

; [SI] the keyword at DI (lower case, 0-terminated), whole word? ZF, SI past it
keyword:
        push si
.k:     mov al, [di]
        or al, al
        jz .end
        mov ah, [si]
        cmp ah, 'A'
        jb .c
        cmp ah, 'Z'
        ja .c
        or ah, 20h
.c:     cmp al, ah
        jne .no
        inc si
        inc di
        jmp .k
.end:   mov al, [si]
        cmp al, ' '
        je .yes
        cmp al, 9
        je .yes
        cmp al, 13
        je .yes
.no:    pop si
        or sp, sp                       ; NZ
        ret
.yes:   add sp, 2
        cmp al, al                      ; ZF
        ret

skipsp: lodsb
        cmp al, ' '
        je skipsp
        cmp al, 9
        je skipsp
        dec si
        ret

; [SI]: "0x61", "61h" or "61" (hex) -> AL, CF if none
hexnum: xor dx, dx
        xor cx, cx
        cmp word [si], 'x0'
        je .x
        cmp word [si], 'X0'
        jne .d
.x:     add si, 2
.d:     lodsb
        mov ah, al
        sub al, '0'
        cmp al, 9
        jbe .add
        mov al, ah
        or al, 20h
        sub al, 'a'
        cmp al, 5
        ja .end
        add al, 10
.add:   xor ah, ah
        shl dx, 4
        add dx, ax
        inc cx
        jmp .d
.end:   mov ax, dx
        cmp cx, 1
        ret

puts:   mov ah, 9
        int 21h
        ret

puthex2:
        push ax
        shr al, 4
        call .nib
        pop ax
        and al, 0Fh
.nib:   add al, '0'
        cmp al, '9'
        jbe .p
        add al, 7
.p:     mov dl, al
        mov ah, 2
        int 21h
        ret

sig:        db 'PKT DRVR'
ipx_type:   db 81h, 37h
pkt_vec:    db 0
msg_ok1:    db 'VMIPX: IPX on the packet driver at INT $'
msg_ok2:    db 'h, $'
msg_auto:   db ' (auto)$'
msg_ok3:    db ', network 00000000, node $'
fmt_names:  dw f_ii, f_8023, f_8022, f_snap
f_ii:       db 'Ethernet II$'
f_8023:     db '802.3$'
f_8022:     db '802.2$'
f_snap:     db 'SNAP$'
kw_8023:    db '802.3', 0
kw_8022:    db '802.2', 0
kw_snap:    db 'snap', 0
kw_ii:      db 'ii', 0
want_vec:   db 0
msg_crlf:   db 13, 10, '$'
msg_already: db 'VMIPX: an IPX driver is loaded already', 13, 10, '$'
msg_nopkt:  db 'VMIPX: no packet driver (load VMPKT first)', 13, 10, '$'
msg_type:   db 'VMIPX: the packet driver refused IPX', 27h, 's frame type', 13, 10, '$'
msg_addr:   db 'VMIPX: the packet driver gave no address', 13, 10, '$'
msg_usage:  db 'usage: VMIPX [packet driver vector, e.g. 0x60] [802.3 | 802.2 | SNAP | II]', 13, 10, '$'
