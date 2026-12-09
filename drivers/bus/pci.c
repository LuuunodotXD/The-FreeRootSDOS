#include "pci.h"
#include "io.h"

#define PCI_ADDR  0xCF8
#define PCI_DATA  0xCFC

static uint32_t pci_addr(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off) {
    return (1U << 31) | ((uint32_t)bus << 16) | ((uint32_t)(slot & 0x1F) << 11)
         | ((uint32_t)(func & 0x07) << 8) | (off & 0xFC);
}

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off) {
    outl(PCI_ADDR, pci_addr(bus, slot, func, off));
    return inl(PCI_DATA);
}

uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off) {
    return (uint16_t)(pci_read32(bus, slot, func, off) >> ((off & 2) * 8));
}

void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off, uint32_t val) {
    outl(PCI_ADDR, pci_addr(bus, slot, func, off));
    outl(PCI_DATA, val);
}

void pci_enable_busmaster(uint8_t bus, uint8_t slot, uint8_t func) {
    uint32_t cmd = pci_read32(bus, slot, func, 0x04);
    cmd |= 0x07;  // I/O + Memory Space + Bus Master (USB OHCI/EHCI usam registradores em memoria)
    pci_write32(bus, slot, func, 0x04, cmd);
}

int pci_find_device(uint16_t vendor, uint16_t device,
                    uint8_t *bus_out, uint8_t *slot_out, uint8_t *func_out) {
    for (uint16_t bus = 0; bus < 256; bus++) {
        for (uint8_t slot = 0; slot < 32; slot++) {
            uint32_t id = pci_read32((uint8_t)bus, slot, 0, 0x00);
            if ((uint16_t)(id & 0xFFFF) != vendor)  continue;
            if ((uint16_t)(id >> 16)    != device)  continue;
            *bus_out  = (uint8_t)bus;
            *slot_out = slot;
            *func_out = 0;
            return 1;
        }
    }
    return 0;
}

int pci_find_class(uint8_t cls, uint8_t sub, int progif, int index,
                   uint8_t *bus_out, uint8_t *slot_out, uint8_t *func_out) {
    int seen = 0;
    for (uint16_t bus = 0; bus < 32; bus++) {          // 32 barramentos bastam e a varredura completa e lenta
        for (uint8_t slot = 0; slot < 32; slot++) {
            uint32_t id = pci_read32((uint8_t)bus, slot, 0, 0x00);
            if ((id & 0xFFFF) == 0xFFFF) continue;                  // slot vazio
            uint8_t hdr = (uint8_t)(pci_read32((uint8_t)bus, slot, 0, 0x0C) >> 16);
            int nfunc = (hdr & 0x80) ? 8 : 1;                       // bit 7 = multifuncao
            for (uint8_t func = 0; func < nfunc; func++) {
                if ((pci_read32((uint8_t)bus, slot, func, 0x00) & 0xFFFF) == 0xFFFF) continue;
                uint32_t cc = pci_read32((uint8_t)bus, slot, func, 0x08);
                if ((uint8_t)(cc >> 24) != cls || (uint8_t)(cc >> 16) != sub) continue;
                if (progif >= 0 && (uint8_t)(cc >> 8) != (uint8_t)progif) continue;
                if (seen++ == index) {
                    *bus_out = (uint8_t)bus; *slot_out = slot; *func_out = func;
                    return 1;
                }
            }
        }
    }
    return 0;
}
