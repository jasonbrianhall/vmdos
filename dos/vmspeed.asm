; VMSPEED.COM: set or show how fast vmdos runs DOS, in percent of full speed.
;   VMSPEED 2      run at 2%      VMSPEED 0.5   half a percent
;   VMSPEED 0.05   five hundredths of a percent
;   VMSPEED 0.002  two thousandths (the finest step: 0.001; below 0.01 the
;                  machine gets a 0.01% slice every few timer ticks)
;   VMSPEED 100    full speed     VMSPEED       show the current setting
; (INT 2Fh AX=5653h, CX = 'TP', EBX = thousandths of a percent or 0; returns
;  EAX = thousandths of a percent, BX = 'VM'. CX = 'HP': BX/AX hundredths.
;  Neither: permille.)
; Ctrl+Shift+F11 / Ctrl+Shift+F12 change it while a program runs.
        cpu 386
        org 100h
        mov si, 81h
        xor ebx, ebx                    ; whole percent
        xor di, di                      ; digits seen
.skip:  lodsb
        cmp al, ' '
        je .skip
        cmp al, 9
        je .skip
.int:   cmp al, '0'
        jb .frac
        cmp al, '9'
        ja .frac
        sub al, '0'
        movzx eax, al
        imul ebx, ebx, 10
        add ebx, eax
        cmp ebx, 100
        jbe .intok
        mov ebx, 100                    ; more than 100%: full speed
.intok: inc di
        lodsb
        jmp .int
.frac:  imul ebx, ebx, 1000             ; percent -> thousandths
        cmp al, '.'
        jne .call
        mov cx, 100                     ; tenths are 100 thousandths
.fdig:  lodsb
        cmp al, '0'
        jb .call
        cmp al, '9'
        ja .call
        sub al, '0'
        movzx eax, al
        movzx edx, cx
        imul eax, edx
        add ebx, eax
        inc di
        mov ax, cx
        mov cl, 10
        div cl
        movzx cx, al
        or cx, cx
        jnz .fdig
.call:  or di, di
        jnz .set
        xor ebx, ebx                    ; no number: just ask
.set:   cmp ebx, 100000
        jbe .ok
        mov ebx, 100000
.ok:    mov ax, 5653h
        mov cx, 5450h                   ; 'TP': thousandths of a percent
        int 2Fh
        cmp bx, 564Dh
        jne .novm
        push eax
        mov dx, msg
        mov ah, 9
        int 21h
        pop eax
        xor edx, edx
        mov ecx, 1000
        div ecx                         ; EAX = percent, EDX = thousandths
        push dx
        call pnum
        pop ax                          ; AX = thousandths, 0-999
        or ax, ax
        jz .pct
        mov bl, 100
        div bl                          ; AL = tenths, AH = the rest
        mov [dig], al
        mov al, ah
        xor ah, ah
        mov bl, 10
        div bl                          ; AL = hundredths, AH = thousandths
        mov [dig + 1], ax
        mov cx, 3                       ; digits to show, trailing zeros dropped
        cmp byte [dig + 2], 0
        jne .dot
        dec cx
        cmp byte [dig + 1], 0
        jne .dot
        dec cx
.dot:   mov dl, '.'
        mov ah, 2
        int 21h
        mov si, dig
.fout:  lodsb
        mov dl, al
        add dl, '0'
        mov ah, 2
        int 21h
        loop .fout
.pct:   mov dx, pct
        mov ah, 9
        int 21h
        mov ax, 4C00h
        int 21h
.novm:  mov dx, novm
        mov ah, 9
        int 21h
        mov ax, 4C01h
        int 21h

pnum:   xor cx, cx                      ; print AX in decimal
.d:     xor dx, dx
        mov bx, 10
        div bx
        push dx
        inc cx
        or ax, ax
        jnz .d
.o:     pop dx
        add dl, '0'
        mov ah, 2
        int 21h
        loop .o
        ret

dig     db 0, 0, 0
msg     db 'vmdos speed: $'
pct     db '% of full (Ctrl+Shift+F11 slower, +F12 faster)', 13, 10, '$'
novm    db 'VMSPEED: not running under vmdos', 13, 10, '$'
