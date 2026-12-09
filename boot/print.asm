; print.asm — rotinas de texto (modo real 16 bits)

; print_str: imprime string em SI terminada em 0
print_str:
    push ax
    push bx
.loop:
    lodsb
    test al, al
    jz .done
    mov ah, 0x0E
    xor bh, bh
    int 0x10
    jmp .loop
.done:
    pop bx
    pop ax
    ret

; print_char: imprime AL
print_char:
    push ax
    push bx
    mov ah, 0x0E
    xor bh, bh
    int 0x10
    pop bx
    pop ax
    ret

; print_nl: \r\n
print_nl:
    push ax
    mov al, 13
    call print_char
    mov al, 10
    call print_char
    pop ax
    ret

; print_hex16: imprime AX em hex (4 dígitos)
print_hex16:
    push cx
    push ax
    mov cx, 4
.loop:
    rol ax, 4
    push ax
    and al, 0x0F
    add al, '0'
    cmp al, '9'+1
    jl .ok
    add al, 'A'-'0'-10
.ok:
    call print_char
    pop ax
    loop .loop
    pop ax
    pop cx
    ret

; print_hex32: imprime EAX em hex (8 dígitos)
print_hex32:
    push eax
    shr eax, 16
    call print_hex16
    pop eax
    push eax
    and eax, 0xFFFF
    call print_hex16
    pop eax
    ret

; print_dec16: imprime AX em decimal
print_dec16:
    push ax
    push bx
    push cx
    push dx
    mov bx, 10
    xor cx, cx
.push_loop:
    xor dx, dx
    div bx
    push dx
    inc cx
    test ax, ax
    jnz .push_loop
.print_loop:
    pop dx
    mov al, dl
    add al, '0'
    call print_char
    loop .print_loop
    pop dx
    pop cx
    pop bx
    pop ax
    ret

; readline: lê linha do teclado para DI (max CX chars), termina em 0
; retorna comprimento em AX
readline:
    push bx
    push cx
    push di
    xor bx, bx
.loop:
    xor ax, ax
    int 0x16
    cmp al, 13        ; Enter
    je .done
    cmp al, 8         ; Backspace
    je .bs
    cmp al, 27        ; ESC
    je .esc
    cmp bx, cx
    jge .loop
    stosb
    inc bx
    call print_char
    jmp .loop
.bs:
    test bx, bx
    jz .loop
    dec bx
    dec di
    mov al, 8
    call print_char
    mov al, ' '
    call print_char
    mov al, 8
    call print_char
    jmp .loop
.esc:
    ; Limpa linha digitada
    test bx, bx
    jz .loop
    push cx
    mov cx, bx
.esc_loop:
    mov al, 8
    call print_char
    mov al, ' '
    call print_char
    mov al, 8
    call print_char
    loop .esc_loop
    pop cx
    ; Reseta DI para início do buffer
    sub di, bx
    xor bx, bx
    jmp .loop
.done:
    mov byte [di], 0
    call print_nl
    mov ax, bx
    pop di
    pop cx
    pop bx
    ret

; strcmpi_rm: compara SI e DI case-insensitive (real mode)
; retorna ZF=1 se iguais
strcmpi_rm:
    push ax
    push bx
    push si
    push di
.loop:
    lodsb
    mov bl, [di]
    inc di
    ; lowercase ambos
    cmp al, 'A'
    jl .skip1
    cmp al, 'Z'
    jg .skip1
    or al, 0x20
.skip1:
    cmp bl, 'A'
    jl .skip2
    cmp bl, 'Z'
    jg .skip2
    or bl, 0x20
.skip2:
    cmp al, bl
    jne .ne
    test al, al
    jz .eq
    jmp .loop
.eq:
    pop di
    pop si
    pop bx
    pop ax
    xor ax, ax   ; ZF=1
    ret
.ne:
    pop di
    pop si
    pop bx
    pop ax
    or ax, 1     ; ZF=0
    ret

; print_hex8: imprime AL em hex (2 digitos)
print_hex8:
    push ax
    shr al, 4
    call .nib
    pop ax
.nib:
    and al, 0x0F
    add al, 0x90                ; truque classico do daa para hex
    daa
    adc al, 0x40
    daa
    call print_char
    ret

; print_dec32: imprime EAX em decimal
print_dec32:
    pushad
    mov ebx, 10
    xor cx, cx
.div:
    xor edx, edx
    div ebx
    push dx
    inc cx
    test eax, eax
    jnz .div
.out:
    pop dx
    mov al, dl
    add al, '0'
    call print_char
    loop .out
    popad
    ret

; print_cstr: imprime a string de SI com a cor BL (atributo VGA de texto)
; Nao mexe no cursor alem de avancar; a string nao pode ter CR/LF.
print_cstr:
    pusha
    mov [.attr], bl
.next:
    lodsb
    test al, al
    jz .end
    mov ah, 0x09                ; escreve caractere com cor, sem mover o cursor
    xor bh, bh
    mov bl, [.attr]
    mov cx, 1
    int 0x10
    mov ah, 0x03                ; le o cursor
    xor bh, bh
    int 0x10
    inc dl
    mov ah, 0x02                ; e avanca uma coluna na mao
    xor bh, bh
    int 0x10
    jmp .next
.end:
    popa
    ret
.attr db 0x07

; print_spaces: imprime CX espacos
print_spaces:
    push ax
    push cx
    test cx, cx
    jz .done
    mov al, ' '
.loop:
    call print_char
    loop .loop
.done:
    pop cx
    pop ax
    ret

; print_dec32_w: imprime EAX em decimal alinhado a direita, largura CX
print_dec32_w:
    pushad
    mov ebx, 10
    mov di, 1                   ; quantidade de digitos
.count:
    xor edx, edx
    div ebx
    test eax, eax
    jz .counted
    inc di
    jmp .count
.counted:
    sub cx, di
    jle .nopad
    call print_spaces
.nopad:
    popad
    call print_dec32
    ret
