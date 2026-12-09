#ifndef FLOPPY_H
#define FLOPPY_H
#include <stdint.h>

// ---- Uso como disco do sistema (HAL de storage, quando o boot e por disquete) ----
int  floppy_init(void);
int  floppy_read (uint32_t lba, uint16_t count, uint8_t *buf);
int  floppy_write(uint32_t lba, uint16_t count, const uint8_t *buf);   // -3 = protegido contra gravacao
void floppy_register(void);   // registra no storage HAL (marca o drive como "do sistema")

// ---- Uso como unidade removivel (o sistema esta em outro disco): FAT12, trocar disquetes ----
#define FLOPPY_ERR_NOCTRL    (-1)   // sem controlador / sem drive
#define FLOPPY_ERR_SYSTEM    (-2)   // o drive e o disco do sistema (boot por disquete)
#define FLOPPY_ERR_WPROTECT  (-3)   // disquete protegido contra gravacao

int  floppy_read_sel (uint32_t lba, uint16_t count, uint8_t *buf);          // no drive escolhido
int  floppy_write_sel(uint32_t lba, uint16_t count, const uint8_t *buf);
int  floppy_select(int unit);                  // 0 = A:, 1 = B: (vale para as chamadas abaixo)
int  floppy_unit_present(int unit);            // a BIOS (CMOS) enxerga esse drive?
int  floppy_media_kb(void);                    // capacidade provavel do disquete detectado (360/720/1200/1440)
int  floppy_attach(void);                      // 0 = pronto (idempotente)
int  floppy_probe(void);                       // detecta a taxa de dados; 0 = ha disquete legivel
int  floppy_set_geometry(uint8_t spt, uint8_t heads, uint32_t total_sectors);   // depois de ler o BPB
void floppy_tick(uint32_t now);                // chamado pelo timer a cada ms: desliga o motor parado
int  floppy_media_changed(void);               // 1 = o disquete foi trocado/retirado desde a ultima vez
void floppy_hold(int on);                      // mantem o motor ligado entre varias chamadas
int  floppy_cmos_type(void);                   // 0=nenhum 1=360K 2=1.2M 3=720K 4=1.44M 5=2.88M

#endif
