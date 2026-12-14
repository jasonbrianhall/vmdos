; VMCACHE.COM: how big vmdos's disk caches for C: are and how they're doing.
;   VMCACHE       show them
;   VMCACHE /Z    the same, then the hit counts back to zero
; (INT 2Fh AX=5643h through vmapi: ES:DI a buffer, CX its size; back: nine
;  dwords, CX bytes, BX = 'VM'. BX=1 zeroes the counts. See disk.c's
;  cache_api.) The sizes are set with diskcache= and wcache= on vmdos's
;  command line, or picked from the RAM when they aren't.
        cpu 386
        org 100h
        mov si, 81h                     ; /Z?
        xor bp, bp
.arg:   lodsb
        cmp al, 13
        je .call
        or al, 20h
        cmp al, 'z'
        jne .arg
        inc bp
.call:  mov ax, bp
        mov [zero], al
        push ds
        pop es
        mov di, info
        mov cx, 36
        xor bx, bx
        mov ax, 5643h
        call vmapi
        cmp bx, 564Dh
        jne .novm
        cmp cx, 36
        jb .novm

        mov dx, m_read                  ; Read cache: N MB
        call puts
        mov eax, [info]
        call pmb
        cmp dword [info], 0
        jne .on
        mov dx, m_off
        call puts
        jmp .wb
.on:    mov dx, m_high                  ; (N MB above 4 GB)
        call puts
        mov eax, [info + 4]
        call pmb
        mov dx, m_high2
        call puts
        mov eax, [info + 8]             ; N MB in use
        call pmb
        mov dx, m_used
        call puts
        mov eax, [info + 32]            ; of N MB on C: and the partitions after it
        call pmb
        mov dx, m_disk
        call puts

        mov dx, m_hits                  ; Hits: N of M (P%)
        call puts
        mov eax, [info + 12]
        call pnum
        mov dx, m_of
        call puts
        mov eax, [info + 12]
        add eax, [info + 16]
        mov [total], eax
        call pnum
        cmp dword [total], 0
        je .nopct
        mov dx, m_lp
        call puts
        mov eax, [info + 12]
        mov ecx, 100
        mul ecx
        div dword [total]
        call pnum
        mov dx, m_rp
        call puts
.nopct: mov dx, m_crlf
        call puts
        cmp dword [info + 20], 0
        je .wb
        mov dx, m_past                  ; Big reads straight from the disk: N KB
        call puts
        mov eax, [info + 20]
        shr eax, 1
        call pnum
        mov dx, m_kb
        call puts

.wb:    mov dx, m_wb                    ; Write-back: N MB, N KB waiting
        call puts
        cmp dword [info + 24], 0
        jne .wbon
        mov dx, m_wboff
        call puts
        jmp .done
.wbon:  mov eax, [info + 24]
        call pmb
        mov dx, m_wait
        call puts
        mov eax, [info + 28]
        call pnum
        mov dx, m_wait2
        call puts
.done:  cmp byte [zero], 0
        je .exit
        mov di, info                    ; /Z: the counts back to zero, now that they're shown
        mov cx, 36
        mov bx, 1
        mov ax, 5643h
        call vmapi
        mov dx, m_zero
        call puts
.exit:  mov ax, 4C00h
        int 21h

.novm:  mov dx, m_novm
        call puts
        mov ax, 4C01h
        int 21h

; EAX KiB as MB (whole, rounded down; 1-1023 KiB: KB)
pmb:    or eax, eax
        jz .mb
        cmp eax, 1024
        jb .kb
.mb:        shr eax, 10
        call pnum
        mov dx, m_mb
        jmp puts
.kb:    call pnum
        mov dx, m_kb0
        jmp puts

; EAX in decimal
pnum:   mov ecx, 10
        xor bx, bx
.d:     xor edx, edx
        div ecx
        push dx
        inc bx
        or eax, eax
        jnz .d
.p:     pop dx
        add dl, '0'
        mov ah, 2
        int 21h
        dec bx
        jnz .p
        ret

puts:   mov ah, 9
        int 21h
        ret

%include "vmapi.inc"

m_read  db 'Read cache:  $'
m_off   db '(off)', 13, 10, '$'
m_high  db ' (above 4 GB: $'
m_high2 db '), $'
m_used  db ' in use, of $'
m_disk  db ' on the disk', 13, 10, '$'
m_hits  db 'Hits:        $'
m_of    db ' of $'
m_lp    db ' ($'
m_rp    db '%)$'
m_past  db 'Big reads straight from the disk: $'
m_kb    db ' KB', 13, 10, '$'
m_wb    db 'Write-back:  $'
m_wboff db '(off: writes go straight to the disk)', 13, 10, '$'
m_wait  db ', $'
m_wait2 db ' KB waiting to be written', 13, 10, '$'
m_mb    db ' MB$'
m_kb0   db ' KB$'
m_crlf  db 13, 10, '$'
m_zero  db 'Hit counts set to zero.', 13, 10, '$'
m_novm  db 'VMCACHE: needs vmdos', 13, 10, '$'
zero    db 0
total   dd 0
info    times 9 dd 0
