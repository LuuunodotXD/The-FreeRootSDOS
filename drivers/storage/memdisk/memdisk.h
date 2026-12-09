#ifndef MEMDISK_H
#define MEMDISK_H
#include <stdint.h>

// Boot por MEMDISK (isolinux/CD): o disco do sistema e uma imagem que ja esta na RAM.
// O loader (loader.asm) deixa o endereco e o tamanho dela em 0x7E40; aqui o kernel le esse
// aviso e trata a imagem como o disco de C: (leitura e gravacao direto na memoria).
//
// Chamar memdisk_detect() logo no inicio do kernel_main (antes de qualquer outra coisa mexer
// na memoria baixa). Se devolver 1, usar memdisk_register() no lugar de floppy/disk.

int  memdisk_detect(void);      // 1 = boot por memdisk (e a imagem e utilizavel)
int  memdisk_present(void);     // 1 = o driver esta ativo (modo live)
void memdisk_register(void);    // registra o driver no HAL de storage
uint32_t memdisk_sectors(void); // tamanho da imagem em setores de 512 bytes
uint32_t memdisk_base(void);    // endereco fisico da imagem (pra reservar no heap)

#endif
