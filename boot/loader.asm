; loader.asm — Stage 2: painel de boot + mini-shell + carrega kernel + VBE
[org 0x8000]
[bits 16]

jmp loader_start

%include "superblock.inc"
%include "print.asm"
%include "disk.asm"
%include "a20.asm"
%include "gdt.asm"

; ================================================================
; Variaveis globais do loader
; ================================================================
boot_drive  db 0
kernel_lba  dd KERNEL_SEG    ; sobrescrito pelo superblock
kernel_secs dd 600
fs_lba      dd 617
fs_secs     dd 2048

cmd_buf     times 64 db 0
sb_buf      times 512 db 0   ; buffer do superblock

COUNT_TICKS equ 90           ; ~5 segundos (18,2 ticks por segundo)
BLOCK_SECS  equ 32           ; setores por leitura (16 KB) - da pra mostrar progresso
BAR_W       equ 24           ; largura da barra de progresso

; ================================================================
; Entrada do Stage 2
; ================================================================
loader_start:
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00

    ; O Stage 1 deixa o drive de boot em DL
    mov [boot_drive], dl

    call print_header
    call load_superblock        ; descobre onde o kernel esta
    call save_memmap            ; mapa E820, o kernel usa para dimensionar o heap
    call memdisk_query          ; boot por memdisk (CD)? avisa o kernel onde a imagem esta
    call print_info             ; (antes do painel: ele mostra se e memdisk)
    call shell_run              ; contagem regressiva / menu

    call load_kernel

    call a20_enable
    jnc .a20_ok
    mov si, msg_a20_err
    mov di, msg_a20_hint
    jmp fatal_msg
.a20_ok:
    mov si, tag_ok
    mov bl, 0x0A
    call print_cstr
    mov si, msg_a20_ok
    call print_str

    call setup_vbe              ; so detecta o modo; o kernel decide o que usar

    mov si, tag_ok
    mov bl, 0x0A
    call print_cstr
    mov si, msg_starting
    call print_str
    mov ebx, [fs_lba]           ; 1o argumento do kernel_main: fs_lba
    movzx edx, byte [boot_drive] ; 2o argumento: drive de boot (00h = disquete, 80h = HD)
    call enter_pmode

.hang:
    hlt
    jmp .hang

; ================================================================
; Cabecalho
; ================================================================
print_header:
    call print_nl
    mov si, msg_title
    mov bl, 0x0F
    call print_cstr
    call print_nl
    mov si, msg_rule
    mov bl, 0x08
    call print_cstr
    call print_nl
    call print_nl
    ret

; ================================================================
; memdisk_query — o boot veio de um MEMDISK (isolinux/CD)?
;
; O memdisk copia a imagem para a RAM e a mostra a BIOS como um disquete (ou disco)
; virtual. Depois do modo protegido nao ha mais BIOS, e o kernel nao teria como ler a
; imagem. Entao, ainda aqui, usamos a "installation check" do memdisk (INT 13h com uma
; assinatura nos registradores) pra descobrir ONDE a imagem esta, e deixamos o aviso
; para o kernel em:
;
;   [0x7E40] dd  magic "MDSK" (0x4B53444D); 0 = nao foi boot por memdisk
;   [0x7E44] dd  endereco fisico da imagem
;   [0x7E48] dd  tamanho em setores
;   [0x7E4C] dd  tamanho do setor, em bits (9 = 512 bytes)
;
; Entrada: boot_drive ja preenchido. Nao altera nenhum registrador.
; ================================================================
MD_INFO   equ 0x7E40
MD_MAGIC  equ 0x4B53444D

memdisk_query:
    pushad
    push es
    xor ax, ax
    mov es, ax
    mov dword [es:MD_INFO], 0       ; comeca como "nao e memdisk"

    mov eax, 0x454D0800             ; "ME" + AH=08h (consulta de parametros)
    mov ecx, 0x444D0000             ; "MD"
    movzx edx, byte [boot_drive]
    or  edx, 0x53490000             ; "IS" + numero do drive
    mov ebx, 0x3F4B0000             ; "K?"
    xor di, di
    int 0x13

    ; MEMDISK responde com "!M" "EM" "DI" "SK" nas partes altas
    shr eax, 16
    cmp ax, 0x4D21
    jne .no
    shr ecx, 16
    cmp cx, 0x4D45
    jne .no
    shr edx, 16
    cmp dx, 0x4944
    jne .no
    shr ebx, 16
    cmp bx, 0x4B53
    jne .no

    ; ES:DI aponta para a estrutura de informacao do memdisk
    mov eax, [es:di + 4]            ; endereco da imagem (memoria alta)
    mov ebx, [es:di + 8]            ; tamanho em setores
    movzx ecx, byte [es:di + 27]    ; tamanho do setor como potencia de 2
    xor dx, dx
    mov es, dx                      ; volta ES para 0 antes de gravar
    mov [es:MD_INFO + 4], eax
    mov [es:MD_INFO + 8], ebx
    mov [es:MD_INFO + 12], ecx
    mov dword [es:MD_INFO], MD_MAGIC

    mov si, tag_ok
    mov bl, 0x0A
    call print_cstr
    mov si, msg_memdisk
    call print_str
    call print_nl
    call print_nl
.no:
    pop es
    popad
    ret

msg_memdisk   db " MEMDISK detectado: imagem na RAM (modo live, nada e gravado no disco)", 0

; ================================================================
; Painel de informacoes: disco, leitura, memoria e kernel
; ================================================================
print_info:
    ; ---- disco de boot ----
    mov si, msg_i_disk
    call print_str
    mov al, [boot_drive]
    cmp al, 0x80
    jae .hd
    mov si, msg_floppy
    call print_str
    add al, 'A'                 ; drive 0 = A:, 1 = B:
    call print_char
    mov al, ':'
    call print_char
    cmp dword [MD_INFO], MD_MAGIC       ; veio por memdisk? entao pode ser um CD/ISO
    jne .disk_done
    mov si, msg_or_cd
    call print_str
    jmp .disk_done
.hd:
    mov si, msg_hd
    call print_str
    movzx eax, byte [boot_drive]
    sub eax, 0x7F               ; 0x80 = disco 1
    call print_dec32
.disk_done:
    call print_nl

    ; ---- modo de leitura ----
    mov si, msg_i_mode
    call print_str
    cmp byte [dk_mode], 1
    jne .chs
    mov si, msg_mode_lba
    call print_str
    jmp .mode_done
.chs:
    mov si, msg_mode_chs
    call print_str
    movzx eax, word [dk_spt]
    call print_dec32
    mov si, msg_spt
    call print_str
    movzx eax, word [dk_heads]
    call print_dec32
    mov si, msg_heads
    call print_str
.mode_done:
    call print_nl

    ; ---- memoria ----
    mov si, msg_i_mem
    call print_str
    call mem_total_kb
    call print_dec32
    mov si, msg_kb
    call print_str
    call print_nl

    ; ---- kernel ----
    mov si, msg_i_kernel
    call print_str
    mov eax, [kernel_secs]
    shr eax, 1                  ; setores de 512 bytes -> KB
    call print_dec32
    mov si, msg_kb
    call print_str
    call print_nl

    ; ---- sistema de arquivos (C:) ----
    mov si, msg_i_fs
    call print_str
    mov si, msg_lba
    call print_str
    mov eax, [fs_lba]
    call print_dec32
    mov si, msg_comma
    call print_str
    mov eax, [fs_secs]
    call print_dec32
    mov si, msg_secs
    call print_str
    call print_nl

    ; ---- disquete: o sistema de arquivos cabe na midia? ----
    cmp byte [boot_drive], 0x80
    jae .fits
    cmp byte [dk_mode], 2
    jne .fits
    movzx eax, word [dk_cyls]   ; total de setores = cilindros * cabecas * setores/trilha
    movzx ecx, word [dk_heads]
    mul ecx
    movzx ecx, word [dk_spt]
    mul ecx
    mov ebx, [fs_lba]
    add ebx, [fs_secs]          ; primeiro setor depois do sistema de arquivos
    cmp ebx, eax
    jbe .fits
    push eax
    push ebx
    mov si, tag_warn
    mov bl, 0x0E
    call print_cstr
    mov si, msg_w_fs1
    call print_str
    pop eax                     ; setor final do sistema de arquivos
    call print_dec32
    mov si, msg_w_fs2
    call print_str
    pop eax                     ; capacidade do disquete
    call print_dec32
    mov si, msg_w_fs3
    call print_str
    call print_nl
    mov si, msg_w_fs4
    call print_str
    call print_nl
.fits:
    call print_nl
    ret

; ---- soma da memoria livre (tipo 1) do mapa salvo em 0x6000 -> EAX em KB ----
mem_total_kb:
    push ecx
    push edx
    push esi
    push edi
    xor edi, edi
    cmp dword [MEMMAP_ADDR], MEMMAP_MAGIC
    jne .done
    mov cx, [MEMMAP_ADDR + 4]
    mov si, MEMMAP_ADDR + 8
.loop:
    test cx, cx
    jz .done
    cmp dword [si + 16], 1
    jne .next
    mov eax, [si + 8]
    shr eax, 10
    mov edx, [si + 12]
    shl edx, 22
    or eax, edx
    add edi, eax
.next:
    add si, 24
    dec cx
    jmp .loop
.done:
    mov eax, edi
    pop edi
    pop esi
    pop edx
    pop ecx
    ret

; ================================================================
; Erros fatais
;   fatal_msg: SI = mensagem, DI = dica (0 = sem dica)
;   fatal_disk: erro de leitura, mostra o codigo da BIOS e o que ele significa
; ================================================================
fatal_disk:
    call print_nl
    mov si, tag_fail
    mov bl, 0x0C
    call print_cstr
    mov si, msg_e_disk
    call print_str
    mov al, [dk_err]
    call print_hex8
    mov si, msg_e_disk2
    call print_str
    call print_bios_err
    call print_nl
    mov di, msg_e_disk_hint
    jmp fatal_tail

fatal_msg:
    push si
    call print_nl
    mov si, tag_fail
    mov bl, 0x0C
    call print_cstr
    pop si
    call print_str
    call print_nl
fatal_tail:
    test di, di
    jz .no_hint
    mov si, di
    call print_str
.no_hint:
    call print_nl
    mov si, msg_press_key
    call print_str
    xor ax, ax
    int 0x16
    ; cai no reboot

reboot_now:
    cli
.kbc_wait:
    in al, 0x64
    test al, 0x02
    jnz .kbc_wait
    mov al, 0xFE
    out 0x64, al                ; pulso de reset via controlador 8042
.halt:
    hlt
    jmp .halt

; ---- texto do ultimo erro da BIOS (dk_err) ----
print_bios_err:
    mov dl, [dk_err]
    mov si, err_tab
.find:
    cmp si, err_tab_end
    jae .unknown
    cmp [si], dl
    je .found
    add si, 3
    jmp .find
.found:
    mov si, [si + 1]
    jmp print_str
.unknown:
    mov si, msg_e_unknown
    jmp print_str

; ================================================================
; Le o superblock (LBA 16)
; ================================================================
load_superblock:
    push es
    mov ax, ds
    mov es, ax
    mov bx, sb_buf
    mov eax, SB_LBA
    mov cx, 1
    call disk_read
    pop es
    jc fatal_disk

    cmp dword [sb_buf + SB_MAGIC], FROS_MAGIC
    jne .no_magic

    mov eax, [sb_buf + SB_KRNL_LBA]
    mov [kernel_lba], eax
    mov eax, [sb_buf + SB_KRNL_SECS]
    mov [kernel_secs], eax
    mov eax, [sb_buf + SB_FS_LBA]
    mov [fs_lba], eax
    mov eax, [sb_buf + SB_FS_SECS]
    mov [fs_secs], eax
    ret

.no_magic:
    mov si, tag_warn
    mov bl, 0x0E
    call print_cstr
    mov si, msg_no_sb
    call print_str
    call print_nl
    ret

; ================================================================
; Carrega o kernel em 0x10000 com barra de progresso
; ================================================================
load_kernel:
    pusha

    mov eax, [kernel_lba]
    mov [.cur_lba], eax
    mov eax, [kernel_secs]
    mov [.remaining], eax
    mov [.total], eax
    mov word [.cur_seg], KERNEL_SEG

    mov si, tag_wait
    mov bl, 0x0E
    call .progress              ; 0%

.loop:
    mov edx, [.remaining]
    test edx, edx
    jz .done
    cmp edx, BLOCK_SECS
    jbe .go
    mov edx, BLOCK_SECS
.go:
    mov bx, [.cur_seg]
    mov es, bx
    xor bx, bx
    mov eax, [.cur_lba]
    mov cx, dx
    call disk_read
    jc .error

    sub [.remaining], edx
    add [.cur_lba], edx
    mov bx, dx
    shl bx, 5                   ; cada setor = 32 paragrafos
    add [.cur_seg], bx

    mov si, tag_wait
    mov bl, 0x0E
    call .progress
    jmp .loop

.error:
    xor ax, ax
    mov es, ax
    popa
    jmp fatal_disk

.done:
    mov si, tag_ok              ; redesenha a linha com [ OK ] e 100%
    mov bl, 0x0A
    call .progress
    call print_nl
    popa
    ret

; ---- desenha a linha de progresso (SI/BL = etiqueta e cor) ----
.progress:
    pushad
    push si
    push bx
    mov eax, [.total]
    sub eax, [.remaining]
    imul eax, eax, 100
    mov ecx, [.total]
    test ecx, ecx
    jnz .div
    mov eax, 100
    jmp .have
.div:
    xor edx, edx
    div ecx
.have:
    mov [.pct], al

    mov si, msg_cr
    call print_str
    pop bx
    pop si
    call print_cstr
    mov si, msg_loading
    call print_str

    movzx ax, byte [.pct]       ; blocos cheios = pct * BAR_W / 100
    mov bx, BAR_W
    mul bx
    mov bx, 100
    div bx
    mov cx, ax
    mov dx, BAR_W
    sub dx, cx
    mov al, 0xDB
    call .rep
    mov al, 0xB0
    mov cx, dx
    call .rep
    mov al, ']'
    call print_char
    mov al, ' '
    call print_char
    movzx ax, byte [.pct]
    call print_dec16
    mov al, '%'
    call print_char
    mov si, msg_pad
    call print_str
    popad
    ret

; imprime AL, CX vezes
.rep:
    test cx, cx
    jz .rep_done
.rep_loop:
    call print_char
    loop .rep_loop
.rep_done:
    ret

.cur_lba:   dd 0
.remaining: dd 0
.total:     dd 0
.cur_seg:   dw 0
.pct:       db 0

; ================================================================
; Contagem regressiva + mini-shell
; ================================================================
shell_run:
    mov si, msg_hint
    call print_str
    call print_nl
    call print_nl

    mov eax, [0x046C]           ; contador de ticks da BDA
    mov [.start], eax
    mov byte [.last], 0xFF

.tick:
    mov ah, 0x01
    int 0x16
    jz .no_key
    xor ax, ax                  ; consome a tecla
    int 0x16
    cmp al, 13
    je .boot_now
    jmp .menu

.no_key:
    mov eax, [0x046C]
    sub eax, [.start]
    cmp eax, COUNT_TICKS
    jae .boot_now

    mov ebx, COUNT_TICKS + 17   ; segundos restantes, arredondando pra cima
    sub ebx, eax
    mov eax, ebx
    xor edx, edx
    mov ecx, 18
    div ecx
    cmp al, [.last]
    je .idle
    mov [.last], al
    mov si, msg_cr
    call print_str
    mov si, msg_count1
    call print_str
    movzx ax, byte [.last]
    call print_dec16
    mov si, msg_count2
    call print_str
.idle:
    sti
    hlt                         ; descansa ate o proximo tick
    jmp .tick

.boot_now:
    call print_nl
    call print_nl
    ret

.menu:
    call print_nl
    call print_nl
    mov si, msg_menu
    call print_str

.prompt:
    mov si, msg_prompt
    mov bl, 0x0B
    call print_cstr
    mov di, cmd_buf
    mov cx, 63
    call readline

    mov si, cmd_buf
    mov al, [si]
    test al, al
    jz .do_boot                 ; so ENTER = boot

    mov si, cmd_buf
    mov di, cmd_boot
    call strcmpi_rm
    jz .do_boot
    mov si, cmd_buf
    mov di, cmd_help
    call strcmpi_rm
    jz .do_help
    mov si, cmd_buf
    mov di, cmd_info
    call strcmpi_rm
    jz .do_info
    mov si, cmd_buf
    mov di, cmd_ver
    call strcmpi_rm
    jz .do_ver
    mov si, cmd_buf
    mov di, cmd_cls
    call strcmpi_rm
    jz .do_cls
    mov si, cmd_buf
    mov di, cmd_mem
    call strcmpi_rm
    jz .do_mem
    mov si, cmd_buf
    mov di, cmd_reboot
    call strcmpi_rm
    jz .do_reboot

    mov si, msg_unknown
    call print_str
    mov si, cmd_buf
    call print_str
    mov si, msg_unknown2
    call print_str
    jmp .prompt

.do_boot:
    call print_nl
    ret

.do_help:
    mov si, msg_help
    call print_str
    jmp .prompt

.do_info:
    call print_info
    jmp .prompt

.do_ver:
    mov si, msg_ver
    call print_str
    jmp .prompt

.do_cls:
    mov ax, 0x0003
    int 0x10
    call print_header
    jmp .prompt

.do_mem:
    call cmd_mem_map
    jmp .prompt

.do_reboot:
    mov si, msg_reboot
    call print_str
    xor ax, ax
    int 0x16
    jmp reboot_now

.start dd 0
.last  db 0xFF

; ================================================================
; save_memmap — salva o mapa de memória para o kernel
;
;   [0x6000] dd  magic "MMAP" (0x50414D4D)
;   [0x6004] dd  número de entradas (0 = nenhuma)
;   [0x6008] entradas de 24 bytes:
;              +0  dq base     +8  dq tamanho
;              +16 dd tipo (1 = usável)   +20 dd atributos ACPI
;
; Usa INT 15h AX=E820h; sem E820, cai para INT 15h AH=88h (KiB acima de 1 MiB)
; e monta uma única entrada sintética. Máximo de 64 entradas (até 0x6608).
; ================================================================
MEMMAP_ADDR   equ 0x6000
MEMMAP_MAGIC  equ 0x50414D4D
MEMMAP_MAX    equ 64

save_memmap:
    pusha
    push es
    xor ax, ax
    mov es, ax

    mov dword [es:MEMMAP_ADDR],   MEMMAP_MAGIC
    mov dword [es:MEMMAP_ADDR+4], 0

    xor ebx, ebx                    ; continuação do E820 (0 = início)
    mov di, MEMMAP_ADDR + 8
    xor bp, bp                      ; entradas gravadas

.e820_loop:
    mov dword [es:di+20], 1         ; atributo padrão caso o BIOS grave só 20 bytes
    mov eax, 0xE820
    mov edx, 0x534D4150             ; "SMAP"
    mov ecx, 24
    int 0x15
    jc .e820_done
    cmp eax, 0x534D4150
    jne .e820_done
    cmp ecx, 20
    jb .e820_next                   ; entrada curta demais: ignora
    mov eax, [es:di+8]              ; tamanho (baixo)
    or  eax, [es:di+12]             ; | tamanho (alto)
    jz .e820_next                   ; tamanho zero: ignora
    inc bp
    add di, 24
    cmp bp, MEMMAP_MAX
    jae .e820_done
.e820_next:
    test ebx, ebx
    jnz .e820_loop

.e820_done:
    test bp, bp
    jnz .store

    ; ---- fallback: AH=88h devolve KiB acima de 1 MiB em AX ----
    mov ah, 0x88
    int 0x15
    jc .store                       ; sem memória conhecida: 0 entradas
    test ax, ax
    jz .store
    movzx eax, ax
    shl eax, 10                     ; KiB -> bytes
    mov di, MEMMAP_ADDR + 8
    mov dword [es:di],    0x100000  ; base
    mov dword [es:di+4],  0
    mov dword [es:di+8],  eax       ; tamanho
    mov dword [es:di+12], 0
    mov dword [es:di+16], 1         ; usável
    mov dword [es:di+20], 0
    mov bp, 1

.store:
    movzx eax, bp
    mov [es:MEMMAP_ADDR+4], eax
    pop es
    popa
    ret

; ================================================================
; Comando "mem": mapa de memoria E820 em formato de tabela
; ================================================================
cmd_mem_map:
    push es
    mov si, msg_mem_header
    call print_str

    xor ebx, ebx
    mov di, 0x5000              ; buffer temporario
    mov ax, ds
    mov es, ax

.loop:
    mov eax, 0xE820
    mov edx, 0x534D4150         ; "SMAP"
    mov ecx, 20
    int 0x15
    jc .done
    cmp eax, 0x534D4150
    jne .done

    mov si, msg_two_sp
    call print_str
    mov eax, [di + 4]           ; base (alta so aparece acima de 4 GB)
    test eax, eax
    jz .base_lo
    call print_hex32
.base_lo:
    mov eax, [di]
    call print_hex32
    mov si, msg_two_sp
    call print_str

    mov eax, [di + 8]           ; tamanho em KB
    shr eax, 10
    mov edx, [di + 12]
    shl edx, 22
    or eax, edx
    mov cx, 9
    call print_dec32_w
    mov si, msg_kb
    call print_str
    mov si, msg_two_sp
    call print_str

    mov eax, [di + 16]
    mov si, msg_mem_use
    cmp eax, 1
    je .show
    mov si, msg_mem_acpi
    cmp eax, 3
    je .show
    mov si, msg_mem_rsv
.show:
    call print_str
    call print_nl
    test ebx, ebx
    jnz .loop

.done:
    call print_nl
    pop es
    ret

; ================================================================
; VBE: detecta e ativa modo gráfico 32bpp
;
; Tenta em ordem: 1024×768 (0x118), 800×600 (0x115), 640×480 (0x112).
; Salva resultado em 0x7E00 (área livre entre MBR e Stage 2).
; O kernel lê essa struct via vbe.h em modo protegido.
; ================================================================
setup_vbe:
    pusha
    push es

    ; Buffer para ModeInfoBlock (256 bytes) em linear 0x1000
    ; Acima da BDA (0x4FF) e bem abaixo do Stage 2 (0x8000)
    mov ax, 0x0100
    mov es, ax
    xor di, di

    ; Tenta modos em ordem decrescente de resolução
    mov cx, 0x118           ; 1024×768×32 (XGA True Color)
    call .probe
    jz  .set

    mov cx, 0x115           ; 800×600×32 (SVGA True Color)
    call .probe
    jz  .set

    mov cx, 0x112           ; 640×480×32 (VGA True Color)
    call .probe
    jz  .set

    jmp .fail               ; nenhum modo 32bpp disponível

; ---- Testa modo CX: retorna ZF=1 se suportado ----
.probe:
    push ax
    push cx
    mov ax, 0x4F01          ; VBE Get Mode Info
    int 0x10
    cmp ax, 0x004F          ; 0x004F = VBE OK
    pop cx
    pop ax
    ret                     ; ZF preservado pelo pop

; ---- Modo suportado: valida e ativa ----
.set:
    ; Bit 7 de ModeAttributes: linear framebuffer disponível
    test word [es:di], 0x0080
    jz  .fail

    ; Salva campos
    mov ax, word [es:di + 0x10]     ; BytesPerScanLine (pitch)
    mov [vbe_pitch], ax
    mov ax, word [es:di + 0x12]     ; XResolution
    mov [vbe_width], ax
    mov ax, word [es:di + 0x14]     ; YResolution
    mov [vbe_height], ax
    mov al, byte [es:di + 0x19]     ; BitsPerPixel
    mov [vbe_bpp], al
    mov eax, dword [es:di + 0x28]   ; PhysBasePtr
    mov [vbe_fb], eax

    ; Mostra o resultado ainda em modo texto
    mov si, tag_ok
    mov bl, 0x0A
    call print_cstr
    mov si, msg_vbe_ok
    call print_str
    movzx eax, word [vbe_width]
    call print_dec32
    mov al, 'x'
    call print_char
    movzx eax, word [vbe_height]
    call print_dec32
    mov al, 'x'
    call print_char
    movzx eax, byte [vbe_bpp]
    call print_dec32
    call print_nl

    ; Ativa modo com linear framebuffer (bit 14 de BX)
    ; A partir daqui não usar mais INT 0x10/AH=0E
    ; Escreve VbeInfo em 0x7E00
    push es
    xor ax, ax
    mov es, ax
    mov dword [es:0x7E00], 0x46454256  ; magic "VBEF"
    mov eax, [vbe_fb]
    mov dword [es:0x7E04], eax
    mov ax, [vbe_width]
    mov word  [es:0x7E08], ax
    mov ax, [vbe_height]
    mov word  [es:0x7E0A], ax
    mov ax, [vbe_pitch]
    mov word  [es:0x7E0C], ax
    mov al, [vbe_bpp]
    mov byte  [es:0x7E0E], al
    pop es
    jmp .done

.fail:
    ; VBE indisponivel: avisa e segue com a VGA padrao
    mov si, tag_warn
    mov bl, 0x0E
    call print_cstr
    mov si, msg_vbe_no
    call print_str

.fail_silent:
    ; Marca magic = 0 (kernel usará VGA 12h como fallback)
    push es
    xor ax, ax
    mov es, ax
    mov dword [es:0x7E00], 0
    pop es

.done:
    pop es
    popa
    ret

; ---- Variáveis do setup_vbe ----
vbe_fb:     dd 0
vbe_width:  dw 0
vbe_height: dw 0
vbe_pitch:  dw 0
vbe_bpp:    db 0

; ================================================================
; Textos (sem acentos: a fonte da BIOS nao tem)
; ================================================================
msg_title     db "  FreeRootSDOS  -  Bootloader v2.0", 0
msg_rule      db "  ------------------------------------", 0

tag_ok        db "[ OK  ]", 0
tag_wait      db "[ ... ]", 0
tag_warn      db "[AVISO]", 0
tag_fail      db "[FALHA]", 0

msg_i_disk    db "  Disco de boot ... ", 0
msg_i_mode    db "  Leitura ......... ", 0
msg_i_mem     db "  Memoria livre ... ", 0
msg_i_kernel  db "  Kernel .......... ", 0
msg_i_fs      db "  Arquivos (C:) ... ", 0
msg_lba       db "LBA ", 0
msg_comma     db ", ", 0
msg_secs      db " setores", 0
msg_w_fs1     db " O sistema de arquivos vai ate o setor ", 0
msg_w_fs2     db ", mas o disquete so tem ", 0
msg_w_fs3     db " setores.", 0
msg_w_fs4     db "         Leituras e gravacoes em C: vao falhar e o boot ficara muito lento.", 13, 10
              db "         Reduza o kernel ou o sistema de arquivos, ou boote por HD.", 0
msg_floppy    db "Disquete ", 0
msg_or_cd     db " ou CDROM (via memdisk)", 0
msg_hd        db "disco rigido ", 0
msg_mode_lba  db "LBA estendido (BIOS moderna)", 0
msg_mode_chs  db "CHS classico (BIOS simples), ", 0
msg_spt       db " setores/trilha, ", 0
msg_heads     db " cabecas", 0
msg_kb        db " KB", 0

msg_hint      db "  Pressione ENTER para iniciar agora, ou outra tecla para abrir o menu.", 0
msg_count1    db "  Iniciando automaticamente em ", 0
msg_count2    db " s...   ", 0
msg_menu      db "  Menu do bootloader. Digite 'boot' para iniciar ou 'help' para ajuda.", 13, 10, 13, 10, 0
msg_prompt    db "boot> ", 0
msg_cr        db 13, 0
msg_pad       db "  ", 0
msg_two_sp    db "  ", 0
msg_loading   db " Carregando kernel  [", 0
msg_a20_ok    db " Linha A20 ativada", 13, 10, 0
msg_vbe_ok    db " Video VBE detectado: ", 0
msg_vbe_no    db " VBE indisponivel, o kernel usa a VGA padrao", 13, 10, 0
msg_starting  db " Iniciando o FreeRootSDOS...", 13, 10, 0
msg_no_sb     db " Superblock nao encontrado, usando valores padrao", 0

msg_a20_err   db "Nao foi possivel ativar a linha A20.", 0
msg_a20_hint  db "  Sem A20 o kernel nao enxerga a memoria acima de 1 MB.", 13, 10
              db "  Tente outra configuracao de BIOS ou outra placa-mae.", 0
msg_e_disk    db " Erro ao ler o disco (codigo 0x", 0
msg_e_disk2   db "): ", 0
msg_e_disk_hint db "  Confira se a imagem/disquete esta bem gravado e se o drive de boot esta certo.", 0
msg_press_key db "  Pressione qualquer tecla para reiniciar...", 0
msg_reboot    db "  Pressione qualquer tecla para reiniciar...", 13, 10, 0

msg_unknown   db "  Comando desconhecido: '", 0
msg_unknown2  db "'. Digite 'help' para ver a lista.", 13, 10, 0
msg_mem_header db "  Inicio      Tamanho     Tipo", 13, 10, 0
msg_mem_use   db "livre", 0
msg_mem_acpi  db "ACPI", 0
msg_mem_rsv   db "reservada", 0

msg_help db \
    "  Comandos disponiveis:", 13, 10, \
    "    boot     inicia o FreeRootSDOS (ENTER sozinho tambem serve)", 13, 10, \
    "    info     mostra disco, memoria e kernel", 13, 10, \
    "    mem      mapa de memoria detalhado", 13, 10, \
    "    ver      versao do bootloader", 13, 10, \
    "    cls      limpa a tela", 13, 10, \
    "    reboot   reinicia o computador", 13, 10, \
    "    help     mostra esta ajuda", 13, 10, 13, 10, 0

msg_ver db "  FreeRootSDOS Bootloader v2.0 (c) 2026", 13, 10, 0

cmd_boot   db "boot", 0
cmd_help   db "help", 0
cmd_info   db "info", 0
cmd_ver    db "ver", 0
cmd_cls    db "cls", 0
cmd_mem    db "mem", 0
cmd_reboot db "reboot", 0

; ---- erros da BIOS (INT 13h) em portugues claro ----
err_tab:
    db 0x00 
    dw s_e00
    db 0x01
    dw s_e01
    db 0x02
    dw s_e02
    db 0x04
    dw s_e04
    db 0x06
    dw s_e06
    db 0x08
    dw s_e08
    db 0x09
    dw s_e09
    db 0x0C
    dw s_e0c
    db 0x10
    dw s_e10
    db 0x20
    dw s_e20
    db 0x40
    dw s_e40
    db 0x80
    dw s_e80
    db 0xAA
    dw s_eaa
err_tab_end:
s_e00 db "a BIOS nao informou o erro (fim do disco ou cilindro alem do limite)", 0
s_e01 db "comando invalido", 0
s_e02 db "marca de endereco nao encontrada", 0
s_e04 db "setor nao encontrado", 0
s_e06 db "disquete trocado durante a leitura", 0
s_e08 db "falha de DMA", 0
s_e09 db "transferencia cruza a fronteira de 64 KB", 0
s_e0c db "tipo de midia nao suportado", 0
s_e10 db "erro de leitura (CRC/ECC)", 0
s_e20 db "falha do controlador de disco", 0
s_e40 db "falha de posicionamento (seek)", 0
s_e80 db "a unidade nao respondeu (sem disco?)", 0
s_eaa db "unidade nao esta pronta", 0
msg_e_unknown db "erro desconhecido", 0
