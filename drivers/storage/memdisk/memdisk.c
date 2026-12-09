// memdisk.c — disco do sistema na RAM (boot por MEMDISK/isolinux)
//
// A BIOS do memdisk some quando entramos em modo protegido, mas a imagem do disquete
// continua inteira na memoria alta. Este driver a usa como se fosse o disco: ler e gravar
// sao copias de memoria. Gravar funciona normalmente, so que nada vai pra midia: ao
// desligar, tudo some (e o esperado de um CD "live").

#include "memdisk.h"
#include "storage.h"
#include <stdint.h>

#define MD_INFO   ((volatile uint32_t *)0x7E40)
#define MD_MAGIC  0x4B53444Du            // "MDSK"
#define SECTOR    512u

static uint8_t *img      = 0;           // inicio da imagem na RAM
static uint32_t nsectors = 0;
static int      live     = 0;           // 1 = o driver foi escolhido

int memdisk_detect(void) {
    if (img) return 1;                  // ja detectado
    if (MD_INFO[0] != MD_MAGIC) return 0;
    uint32_t base = MD_INFO[1];
    uint32_t secs = MD_INFO[2];
    uint32_t bits = MD_INFO[3];
    // So imagens de setor de 512 bytes, acima de 1 MB e com tamanho que faca sentido
    if (bits != 9 || secs == 0 || base < 0x100000u) return 0;
    if (secs > 0xFFFFFFFFu / SECTOR || base + secs * SECTOR < base) return 0;   // estouro de 32 bits
    img      = (uint8_t *)base;
    nsectors = secs;
    return 1;
}

int      memdisk_present(void) { return live; }
uint32_t memdisk_sectors(void) { return nsectors; }
uint32_t memdisk_base(void)    { return (uint32_t)img; }

static void copy(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
}

static int md_init(void) {
    if (!memdisk_detect()) return -1;
    live = 1;
    return 0;
}

static int md_read(uint32_t lba, uint16_t count, uint8_t *buf) {
    if (!img || count == 0) return -1;
    if (lba >= nsectors || count > nsectors - lba) return -1;       // fora da imagem
    copy(buf, img + lba * SECTOR, (uint32_t)count * SECTOR);
    return 0;
}

static int md_write(uint32_t lba, uint16_t count, const uint8_t *buf) {
    if (!img || count == 0) return -1;
    if (lba >= nsectors || count > nsectors - lba) return -1;
    copy(img + lba * SECTOR, buf, (uint32_t)count * SECTOR);
    return 0;
}

static StorageDriver md_drv = {
    "MEMDISK (RAM)", md_init, md_read, md_write
};

void memdisk_register(void) { storage_register(&md_drv); }
