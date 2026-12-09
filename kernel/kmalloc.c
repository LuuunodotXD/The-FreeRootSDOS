// kmalloc.c
// Alocador de heap com bitmap de blocos fixos de 16 bytes, dimensionado pela RAM.
//
// Heap:
//   começa logo depois do .bss do kernel (_bss_end, alinhado a 4 KiB)
//   tamanho = clamp(RAM_disponivel / 4, 512 KiB, 8 MiB)
//   RAM_disponivel = fim da região usável do mapa E820 (que contém o heap) - início do heap
//   o mapa é salvo pelo loader em 0x6000 (ver save_memmap em loader.asm)
//
// Layout dentro da região do heap:
//   [ bitmap (1 bit por bloco) ][ blocos de dados de 16 bytes ... ]
//
// kmalloc(size) encontra N blocos contíguos livres (first-fit a partir de uma
// dica, pulando bytes do bitmap totalmente ocupados) e marca como usados.
// O primeiro bloco de cada alocação guarda um cabeçalho com o total de blocos
// (+1 bloco de overhead por alocação).
//
// Bloco "pinned" (bit 31 do cabeçalho): pertence a um cache do sistema; kfree()
// comum o ignora, só kfree_owned() libera. kfree() também ignora ponteiros
// inválidos ou já liberados.

#include <stdint.h>
#include "kmalloc.h"

#ifndef HEAP_BASE_ADDR
extern char _bss_end;                       // definido pelo linker.ld
#define HEAP_BASE_ADDR  (((uint32_t)(uintptr_t)&_bss_end + 4095u) & ~4095u)
#endif

#ifndef E820_ADDR
#define E820_ADDR       0x6000u             // onde o loader grava o mapa de memória
#endif
#define E820_MAGIC      0x50414D4Du         // "MMAP"
#define E820_MAX        64

#define BLOCK_SIZE      16u
#define HEAP_MIN        (512u * 1024u)
#define HEAP_MAX        (8u * 1024u * 1024u)
#define PINNED_FLAG     0x80000000u

typedef struct {
    uint64_t base;
    uint64_t len;
    uint32_t type;      // 1 = usável
    uint32_t attr;
} __attribute__((packed)) E820Ent;

static uint8_t *bitmap;         // dentro do heap
static uint32_t heap_data;      // endereço do primeiro bloco de dados
static uint32_t nblocks;        // blocos de dados
static uint32_t free_blocks;
static uint32_t hint;           // por onde começar a próxima busca

#ifdef KMALLOC_TEST
extern void kmalloc_test_panic(const char *msg);
#define NO_RAM(msg)  kmalloc_test_panic(msg)
#else
// Mensagem direto na memória de vídeo (o terminal ainda não está pronto) e para.
static void no_ram(const char *msg) {
    volatile uint16_t *vga = (volatile uint16_t *)0xB8000;
    const char *t = "ERRO: ";
    int i = 0;
    for (; *t; t++) vga[i++] = (uint16_t)(0x4F00 | (uint8_t)*t);
    for (; *msg && i < 80; msg++) vga[i++] = (uint16_t)(0x4F00 | (uint8_t)*msg);
    for (;;) __asm__ volatile ("cli; hlt");
}
#define NO_RAM(msg)  no_ram(msg)
#endif

static int bitmap_get(uint32_t blk) {
    return (bitmap[blk >> 3] >> (blk & 7)) & 1;
}

static void bitmap_set(uint32_t blk, int used) {
    if (used) bitmap[blk >> 3] |=  (uint8_t)(1u << (blk & 7));
    else      bitmap[blk >> 3] &= (uint8_t)~(1u << (blk & 7));
}

void kmalloc_init(void) {
    nblocks = 0;
    free_blocks = 0;
    hint = 0;

    uint32_t base = HEAP_BASE_ADDR;

    // Procura no mapa E820 a região usável (tipo 1) que contém o início do heap
    const uint32_t *hdr = (const uint32_t *)(uintptr_t)E820_ADDR;
    uint64_t region_end = 0;
    if (hdr[0] == E820_MAGIC) {
        uint32_t n = hdr[1];
        if (n > E820_MAX) n = E820_MAX;
        const E820Ent *e = (const E820Ent *)(uintptr_t)(E820_ADDR + 8);
        for (uint32_t i = 0; i < n; i++) {
            if (e[i].type == 1 && e[i].base <= base && (uint64_t)base < e[i].base + e[i].len) {
                region_end = e[i].base + e[i].len;
                break;
            }
        }
    }
    if (!region_end) {
        NO_RAM("mapa de memoria ausente ou sem RAM para o heap");
        return;
    }
    if (region_end > 0xFFFFF000ull) region_end = 0xFFFFF000ull;    // limite de 4 GiB (32 bits)

    uint32_t avail = (uint32_t)region_end - base;                   // RAM disponível a partir do heap
    if (avail < HEAP_MIN) {
        NO_RAM("RAM insuficiente (minimo ~2 MiB)");
        return;
    }

    // Tamanho proporcional: 1/4 da RAM disponível, entre 512 KiB e 8 MiB
    uint32_t heap = avail / 4;
    if (heap < HEAP_MIN) heap = HEAP_MIN;
    if (heap > HEAP_MAX) heap = HEAP_MAX;
    heap &= ~(BLOCK_SIZE - 1u);

    // Bitmap no início da região; o resto são blocos de dados
    uint32_t bm_bytes   = ((heap / BLOCK_SIZE) + 7u) / 8u;
    uint32_t bm_aligned = (bm_bytes + BLOCK_SIZE - 1u) & ~(BLOCK_SIZE - 1u);

    bitmap    = (uint8_t *)(uintptr_t)base;
    heap_data = base + bm_aligned;
    nblocks   = (heap - bm_aligned) / BLOCK_SIZE;
    for (uint32_t i = 0; i < bm_aligned; i++) bitmap[i] = 0;
    free_blocks = nblocks;
}

// Procura 'total' blocos livres contíguos em [from, nblocks). Devolve o índice ou -1.
// Pula bytes do bitmap totalmente ocupados (8 blocos por vez).
static int find_run(uint32_t total, uint32_t from) {
    uint32_t i = from, start = 0, count = 0;
    while (i < nblocks) {
        if ((i & 7) == 0 && bitmap[i >> 3] == 0xFF) { count = 0; i += 8; continue; }
        if (!bitmap_get(i)) {
            if (count == 0) start = i;
            if (++count == total) return (int)start;
        } else {
            count = 0;
        }
        i++;
    }
    return -1;
}

void *kmalloc(uint32_t size) {
    if (!nblocks || size == 0) return 0;
    if (size > nblocks * BLOCK_SIZE) return 0;                 // também evita overflow abaixo

    uint32_t total = (size + BLOCK_SIZE - 1) / BLOCK_SIZE + 1; // +1 bloco de cabeçalho
    if (total > nblocks) return 0;

    int start = find_run(total, hint);
    if (start < 0 && hint > 0) start = find_run(total, 0);     // volta ao começo
    if (start < 0) return 0;

    for (uint32_t i = (uint32_t)start; i < (uint32_t)start + total; i++) bitmap_set(i, 1);
    free_blocks -= total;
    hint = (uint32_t)start + total;
    if (hint >= nblocks) hint = 0;

    *(uint32_t *)(uintptr_t)(heap_data + (uint32_t)start * BLOCK_SIZE) = total;
    return (void *)(uintptr_t)(heap_data + ((uint32_t)start + 1) * BLOCK_SIZE);
}

// Aloca bloco "pinned": kfree() comum não o libera (use kfree_owned)
void *kmalloc_pinned(uint32_t size) {
    void *p = kmalloc(size);
    if (p) *(uint32_t *)((uint32_t)(uintptr_t)p - BLOCK_SIZE) |= PINNED_FLAG;
    return p;
}

// Valida o ponteiro e devolve o índice do bloco de cabeçalho (ou -1 se inválido)
static int hdr_index(void *ptr) {
    if (!nblocks) return -1;
    uint32_t addr = (uint32_t)(uintptr_t)ptr;
    if (addr < heap_data + BLOCK_SIZE || addr >= heap_data + nblocks * BLOCK_SIZE) return -1;  // fora do heap
    if ((addr - heap_data) % BLOCK_SIZE) return -1;                                           // desalinhado
    int start = (int)((addr - BLOCK_SIZE - heap_data) / BLOCK_SIZE);
    if (!bitmap_get((uint32_t)start)) return -1;                                              // já livre
    return start;
}

static void release_blocks(int start) {
    uint32_t total = *(uint32_t *)(uintptr_t)(heap_data + (uint32_t)start * BLOCK_SIZE) & ~PINNED_FLAG;
    if (total == 0 || (uint32_t)start + total > nblocks) return;   // cabeçalho corrompido: não mexe
    for (uint32_t i = (uint32_t)start; i < (uint32_t)start + total; i++) bitmap_set(i, 0);
    free_blocks += total;
    if ((uint32_t)start < hint) hint = (uint32_t)start;
}

void kfree(void *ptr) {
    if (!ptr) return;
    int start = hdr_index(ptr);
    if (start < 0) return;
    if (*(uint32_t *)(uintptr_t)(heap_data + (uint32_t)start * BLOCK_SIZE) & PINNED_FLAG) return;  // do cache: ignora
    release_blocks(start);
}

// Libera de verdade (inclusive blocos pinned) — só o dono do bloco deve chamar
void kfree_owned(void *ptr) {
    if (!ptr) return;
    int start = hdr_index(ptr);
    if (start < 0) return;
    release_blocks(start);
}

uint32_t kmalloc_free(void)  { return free_blocks * BLOCK_SIZE; }
uint32_t kmalloc_total(void) { return nblocks * BLOCK_SIZE; }
