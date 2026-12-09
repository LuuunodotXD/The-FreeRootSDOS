; disk.asm — leitura de disco com BIOS (compartilhado pelo Stage 1 e Stage 2)
;
; Tenta primeiro o LBA estendido (int 13h/42h). Se a BIOS nao tiver as
; extensoes (comum em 386/486 antigos e em muito disquete), cai para CHS
; (int 13h/02h), calculando a geometria com int 13h/08h.
;
; Interface:
;   disk_read: EAX=LBA, ES:BX=destino, CX=setores (1-127)
;              retorna CF=1 em erro; o ultimo codigo da BIOS fica em dk_err
;   boot_drive: variavel byte que o chamador precisa definir
;   DS precisa ser 0 na chamada

disk_read:
    pusha
    mov [dk_lba], eax           ; guarda os parametros antes da deteccao
    mov [dk_cnt], cx            ; (a BIOS destroi os registradores)
    mov [dk_off], bx
    mov [dk_seg], es
    cmp byte [dk_mode], 0
    jne .go
    call dk_detect              ; descobre EDD ou CHS (so na primeira vez)
.go:
    cmp byte [dk_mode], 1
    jne .chs

    ; ---------- caminho EDD (42h) ----------
    mov byte [dk_try], 3
.edd_try:
    mov ax, [dk_cnt]
    mov [dk_dap + 2], ax
    mov ax, [dk_off]
    mov [dk_dap + 4], ax
    mov ax, [dk_seg]
    mov [dk_dap + 6], ax
    mov eax, [dk_lba]
    mov [dk_dap + 8], eax
    mov si, dk_dap
    mov ah, 0x42
    mov dl, [boot_drive]
    int 0x13
    jnc .ok
    mov [dk_err], ah
    call dk_reset
    dec byte [dk_try]
    jnz .edd_try
%ifndef DK_LEAN
    ; EDD falhou de vez: tenta o caminho antigo antes de desistir
    call dk_geometry
    mov byte [dk_mode], 2
%else
    jmp .fail
%endif

    ; ---------- caminho CHS (02h) ----------
.chs:
.next:
    cmp word [dk_cnt], 0
    je .ok

    ; LBA -> setor/cabeca/cilindro
    mov eax, [dk_lba]
    xor edx, edx
    movzx ecx, word [dk_spt]
    div ecx                     ; eax = trilha, edx = setor (base 0)
    mov si, dx                  ; guarda o setor
    xor edx, edx
    movzx ecx, word [dk_heads]
    div ecx                     ; eax = cilindro, edx = cabeca
    cmp eax, 1023
    ja .fail
    mov [dk_head], dl
    mov ch, al
    mov cl, ah
    shl cl, 6
    mov bx, si
    inc bx
    or cl, bl
    mov [dk_cx], cx

    ; quantos setores cabem neste pedaco?
    mov ax, [dk_spt]
    sub ax, si                  ; ate o fim da trilha
    cmp ax, [dk_cnt]
    jbe .lim1
    mov ax, [dk_cnt]
.lim1:
%ifndef DK_LEAN
    mov bx, [dk_seg]            ; limite de 64 KB do DMA
    shl bx, 4
    add bx, [dk_off]            ; baixo 16 bits do endereco fisico
    mov cx, bx
    neg cx                      ; bytes ate a fronteira
    jz .lim2                    ; 0 = alinhado, cabe tudo
    shr cx, 9
    jnz .room
    mov cx, 1                   ; deslocamento torto: o minimo
.room:
    cmp ax, cx
    jbe .lim2
    mov ax, cx
.lim2:
%endif
    mov [dk_n], ax

    mov byte [dk_try], 3
.chs_try:
    mov es, [dk_seg]
    mov bx, [dk_off]
    mov cx, [dk_cx]
    mov dh, [dk_head]
    mov dl, [boot_drive]
    mov al, [dk_n]
    mov ah, 0x02
    int 0x13
    jnc .chunk_ok
    mov [dk_err], ah
    call dk_reset
    dec byte [dk_try]
    jnz .chs_try
.fail:
    stc
    jmp .exit

.chunk_ok:
    movzx eax, word [dk_n]
    add [dk_lba], eax
    sub [dk_cnt], ax
    shl ax, 5                   ; 512 bytes = 32 paragrafos
    add [dk_seg], ax
    jmp .next

.ok:
    clc
.exit:
    popa                        ; popa nao mexe nas flags
    ret

; ---- reset do controlador de disco ----
dk_reset:
    xor ah, ah
    mov dl, [boot_drive]
    int 0x13
    ret

; ---- decide o modo (1 = EDD, 2 = CHS) ----
dk_detect:
    mov ah, 0x41
    mov bx, 0x55AA
    mov dl, [boot_drive]
    int 0x13
    jc .chs
    cmp bx, 0xAA55
    jne .chs
    test cl, 1                  ; bit 0 = suporta 42h
    jz .chs
    mov byte [dk_mode], 1
    ret
.chs:
    mov byte [dk_mode], 2
    ; segue para dk_geometry

; ---- geometria via 08h; se a BIOS nao responder, usa um padrao ----
dk_geometry:
    push es
    xor di, di
    mov ah, 0x08
    mov dl, [boot_drive]
    int 0x13
    pop es
    jc .def
    mov al, cl
    and al, 0x3F                ; setores por trilha
    jz .def
    xor ah, ah
    mov [dk_spt], ax
    movzx ax, dh
    inc ax                      ; cabecas = ultimo indice + 1
    mov [dk_heads], ax
%ifndef DK_LEAN
    mov al, ch                  ; cilindros = (CH + 2 bits altos de CL) + 1
    mov ah, cl
    shr ah, 6
    inc ax
    mov [dk_cyls], ax
    call dk_probe_media
%endif
    ret
.def:
    mov word [dk_spt], 18       ; disquete 1.44 MB
    mov word [dk_heads], 2
    cmp byte [boot_drive], 0x80
    jb .fim
%ifndef DK_LEAN
    mov word [dk_spt], 63       ; HD generico
    mov word [dk_heads], 16
%endif
.fim:
    ret

%ifndef DK_LEAN
; ---- disquete: descobre os setores/trilha da MIDIA ----
; A int 13h/08h responde com o maximo do DRIVE (ex.: 36 num 2.88 MB), mas o
; disquete inserido pode ser de 1.44 MB (18). Se o calculo CHS usar o valor
; errado, a leitura funciona nas primeiras trilhas e depois da "setor nao
; encontrado". Entao testa de verdade: le o ultimo setor de cada candidato.
DK_SCRATCH equ 0x5000           ; area livre para a leitura de teste

dk_probe_media:
    cmp byte [boot_drive], 0x80
    jae .done                   ; disco rigido: confia na BIOS
    mov si, .cands
.next:
    lodsb
    test al, al
    jz .done                    ; nenhum respondeu: fica com o valor da BIOS
    cmp al, [dk_spt]
    ja .next                    ; candidato maior que o drive nao interessa
    mov [.try], al
    mov byte [dk_try], 3
.retry:
    push es
    xor bx, bx
    mov es, bx
    mov bx, DK_SCRATCH
    mov cl, [.try]              ; setor = candidato, trilha 0, cabeca 0
    xor ch, ch
    xor dh, dh
    mov dl, [boot_drive]
    mov ax, 0x0201
    int 0x13
    pop es
    jnc .found
    mov [dk_err], ah
    call dk_reset
    cmp byte [dk_err], 0x04     ; setor inexistente: nao adianta repetir
    je .next
    dec byte [dk_try]
    jnz .retry
    jmp .next
.found:
    movzx ax, byte [.try]
    mov [dk_spt], ax
.done:
    ret
.cands db 36, 18, 15, 9, 8, 0
.try   db 0
%endif

; ---- dados do driver de disco ----
dk_mode  db 0                   ; 0 = nao detectado, 1 = EDD, 2 = CHS
dk_try   db 0
dk_head  db 0
dk_err   db 0                   ; ultimo codigo de erro da BIOS
dk_spt   dw 18
dk_heads dw 2
dk_cyls  dw 80                  ; so o Stage 2 usa (checagem de tamanho do disquete)
dk_n     dw 0
dk_cx    dw 0
dk_cnt   dw 0
dk_off   dw 0
dk_seg   dw 0
dk_lba   dd 0
dk_dap:  db 0x10, 0
         dw 0, 0, 0
         dd 0, 0
