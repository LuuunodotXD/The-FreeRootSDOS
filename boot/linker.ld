ENTRY(_start)

SECTIONS
{
    . = 0x10000;

    .text : {
        /* entry.o PRIMEIRO — garante _start exatamente em 0x10000 */
        entry.o(.text)
        *(.text .text.*)
    }

    .rodata : { *(.rodata .rodata.*) }

    .data : { *(.data .data.*) }

    /* text+data precisam caber abaixo da stack do loader (esp = 0x90000) */
    ASSERT(. < 0x90000, "kernel text/data invadiu a stack em 0x90000")

    /* BSS em 1 MB: acima da janela VGA/ROM (0xA0000-0xFFFFF) */
    . = 0x100000;
    .bss : {
        _bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    }
}
