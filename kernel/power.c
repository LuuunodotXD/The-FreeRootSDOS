// power.c -- desligar o PC pelo ACPI
//
// Em PC real o unico jeito de desligar e escrever no registrador PM1a_CNT do chipset o tipo de
// "sono" S5 (soft-off). Os numeros vem das tabelas ACPI que a BIOS deixa na memoria:
//   RSDP (acha no EBDA ou em 0xE0000-0xFFFFF) -> RSDT -> FADT ("FACP") -> porta PM1a_CNT
//   e o objeto \_S5_ dentro da DSDT -> valor SLP_TYP.
// Sem interpretador AML: so se procura os bytes de "_S5_" na DSDT, como os outros SOs pequenos fazem.
#include "power.h"
#include "io.h"
#include <stdint.h>

typedef struct { uint16_t pm1a, pm1b, smi; uint8_t enable; uint16_t typa, typb; } AcpiPm;

static int same(const uint8_t *p, const char *s, int n) {
    for (int i = 0; i < n; i++) if (p[i] != (uint8_t)s[i]) return 0;
    return 1;
}
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static int sum_zero(const uint8_t *p, uint32_t n) {
    uint8_t s = 0;
    while (n--) s = (uint8_t)(s + *p++);
    return s == 0;
}

// Procura "RSD PTR " (alinhado em 16 bytes, soma dos 20 primeiros = 0) num trecho de memoria
static const uint8_t *rsdp_scan(const uint8_t *p, uint32_t len) {
    for (uint32_t i = 0; i + 20 <= len; i += 16)
        if (same(p + i, "RSD PTR ", 8) && sum_zero(p + i, 20)) return p + i;
    return 0;
}

// Le a RSDT/FADT/DSDT a partir do RSDP. Devolve 1 se achou as portas e o valor do S5.
static int acpi_parse(const uint8_t *rsdp, AcpiPm *o) {
    const uint8_t *rsdt = (const uint8_t *)(uintptr_t)rd32(rsdp + 16);
    if (!rsdt || !same(rsdt, "RSDT", 4)) return 0;
    uint32_t n = (rd32(rsdt + 4) - 36) / 4;
    const uint8_t *f = 0;
    for (uint32_t i = 0; i < n && !f; i++) {
        const uint8_t *t = (const uint8_t *)(uintptr_t)rd32(rsdt + 36 + i * 4);
        if (t && same(t, "FACP", 4)) f = t;
    }
    if (!f) return 0;
    o->smi = (uint16_t)rd32(f + 48);  o->enable = f[52];
    o->pm1a = (uint16_t)rd32(f + 64); o->pm1b = (uint16_t)rd32(f + 68);
    const uint8_t *d = (const uint8_t *)(uintptr_t)rd32(f + 40);
    if (!o->pm1a || !d || !same(d, "DSDT", 4)) return 0;

    uint32_t len = rd32(d + 4);
    for (uint32_t i = 36; i + 12 < len; i++) {              // \_S5_ { Package { typa, typb, ... } }
        const uint8_t *s = d + i;
        if (!same(s, "_S5_", 4) || s[4] != 0x12 || (s[-1] != 0x08 && !(s[-1] == '\\' && s[-2] == 0x08))) continue;
        s += 5 + ((s[5] & 0xC0) >> 6) + 2;                  // pula o tamanho do pacote e a contagem
        if (*s == 0x0A) s++;                                // numeros pequenos vem com prefixo 0x0A
        o->typa = *s++;
        if (*s == 0x0A) s++;
        o->typb = *s;
        return 1;
    }
    return 0;
}

static void acpi_off(const AcpiPm *a) {
    if (!(inw(a->pm1a) & 1) && a->smi && a->enable) {       // ACPI ainda desligado: a BIOS liga a pedido
        outb(a->smi, a->enable);
        for (int i = 0; i < 100000 && !(inw(a->pm1a) & 1); i++) io_wait();
    }
    outw(a->pm1a, (uint16_t)((a->typa << 10) | 0x2000));    // SLP_TYP + SLP_EN
    if (a->pm1b) outw(a->pm1b, (uint16_t)((a->typb << 10) | 0x2000));
}

void power_off(void) {
    __asm__ volatile("cli");
    uintptr_t bda = 0x40E;                                  // segmento do EBDA, guardado pela BIOS
    __asm__("" : "+r"(bda));                                // (o compilador nao pode saber que e um endereco fixo)
    const uint8_t *r = rsdp_scan((const uint8_t *)((uintptr_t)(*(volatile uint16_t *)bda) << 4), 1024);
    if (!r) r = rsdp_scan((const uint8_t *)0xE0000, 0x20000);
    AcpiPm a;
    if (r && acpi_parse(r, &a)) acpi_off(&a);
    // Emuladores (QEMU novo, QEMU/Bochs antigo, VirtualBox)
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    outw(0x4004, 0x3400);
}
