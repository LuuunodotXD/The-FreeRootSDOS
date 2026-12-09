#ifndef VBE_H
#define VBE_H
#include <stdint.h>

// O loader.asm escreve esta struct em 0x7E00 (modo real, antes de entrar
// em modo protegido). O kernel lê em modo protegido — virtual == físico.

#define VBE_INFO_ADDR  0x7E00
#define VBE_MAGIC      0x46454256u  // "VBEF" little-endian

typedef struct {
    uint32_t magic;    // VBE_MAGIC se VBE ativo; 0 caso contrário
    uint32_t fb_addr;  // endereço físico do framebuffer linear
    uint16_t width;    // largura em pixels
    uint16_t height;   // altura em pixels
    uint16_t pitch;    // bytes por linha (stride)
    uint8_t  bpp;      // bits por pixel (sempre 32)
    uint8_t  reserved;
} __attribute__((packed)) VbeInfo;

static inline VbeInfo *vbe_get_info(void) {
    return (VbeInfo *)(uintptr_t)VBE_INFO_ADDR;
}

static inline int vbe_available(void) {
    return vbe_get_info()->magic == VBE_MAGIC;
}

#endif
