; dostabs: where DOS's list of lists (INT 21h AH=52h) and swappable data area
; (AX=5D06h) are, for vmdos to take the letters of empty drives away with
; (INT 2Fh AX=5647h BX=5, src/nodrive.c). At a driver's init; an older vmdos
; answers FFFFh and nothing happens. Needs vmapi.inc. Registers kept.
dostabs:
        push ax
        push bx
        push cx
        push dx
        push si
        push di
        push ds
        push es
        mov ax, 5D06h
        int 21h                         ; DS:SI
        jc .out
        push ds
        push si
        mov ah, 52h
        int 21h                         ; ES:BX
        mov di, bx
        pop si
        pop dx
        mov ax, 5647h
        mov bx, 5
        call vmapi
.out:   pop es
        pop ds
        pop di
        pop si
        pop dx
        pop cx
        pop bx
        pop ax
        ret
