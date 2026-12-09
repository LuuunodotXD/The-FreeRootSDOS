; boot.asm — Stage 1: carrega Stage 2 e pula para ele
[org 0x7C00]
[bits 16]

%include "superblock.inc"
%define DK_LEAN                 ; Stage 1: versao enxuta do driver (512 bytes!)

start:
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    mov [boot_drive], dl

    ; Carrega Stage 2 (LBA 1, 15 setores) para 0x0800:0x0000
    mov bx, STAGE2_SEG
    mov es, bx
    xor bx, bx
    mov eax, STAGE2_LBA
    mov cx, STAGE2_SECS
    call disk_read
    jc disk_err

    ; Passa drive e pula para Stage 2
    mov dl, [boot_drive]
    jmp STAGE2_SEG:0x0000

disk_err:
    mov si, msg_err
    call print16
    mov al, [dk_err]            ; mostra o codigo da BIOS em hex
    call print_hex8
.halt:
    hlt
    jmp .halt

%include "disk.asm"

print16:
    lodsb
    test al, al
    jz .done
    mov ah, 0x0E
    xor bh, bh
    int 0x10
    jmp print16
.done:
    ret

; imprime AL em hex (2 digitos)
print_hex8:
    mov cl, al
    shr al, 4
    call .nib
    mov al, cl
.nib:
    and al, 0x0F
    add al, 0x90                ; truque classico do daa para hex
    daa
    adc al, 0x40
    daa
    mov ah, 0x0E
    xor bh, bh
    int 0x10
    ret

boot_drive db 0
msg_err    db "Boot error ", 0

times 510 - ($ - $$) db 0
dw 0xAA55
