[bits 32]
global _start
extern kernel_main
extern _bss_start
extern _bss_end

section .text
_start:
    ; Zera BSS
    cld
    mov edi, _bss_start
    mov ecx, _bss_end
    sub ecx, edi
    xor eax, eax
    rep stosb

    ; EBX = fs_lba e EDX = drive de boot (passados pelo bootloader)
    ; kernel_main(fs_lba, boot_drive): em cdecl o ultimo argumento vai primeiro
    push edx        ; argumento 2: boot_drive
    push ebx        ; argumento 1: fs_lba
    call kernel_main

.hang:
    hlt
    jmp .hang
