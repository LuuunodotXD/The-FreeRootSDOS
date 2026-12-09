// floppy.c - controlador de disquete (FDC 82077/8272), ate 2 drives (0 = A:, 1 = B:), DMA canal 2, por polling.
//
// Dois usos:
//   1) disco do sistema (HAL de storage): quando o boot e por disquete -> floppy_init/read/write.
//   2) unidade removivel (sistema em outro disco): floppy_attach + floppy_probe + FAT12.
//
// O que este driver faz (alem do basico):
//   - SEEK explicito antes de trocar de cilindro (o FDC nao move a cabeca sozinho)
//   - transfere ate uma trilha inteira por comando (senao, em hardware real, cada setor custa
//     uma volta do disco: ~3,6 s por trilha de 18 setores)
//   - timeouts em milissegundos (nao em iteracoes de laco)
//   - detecta troca de disquete (bit 7 do registrador DIR, 0x3F7)
//   - detecta a taxa de dados (500 / 300 / 250 kbps): 1.44M, 1.2M, 720K, 360K
//   - mantem o motor ligado enquanto o chamador pedir (floppy_hold)
//   - dois drives: floppy_select(n) escolhe o drive das chamadas seguintes; cada um tem a sua
//     geometria, taxa, posicao da cabeca e motor
#include "floppy.h"
#include "storage.h"
#include "idt.h"   // timer_get_ticks
#include "io.h"
#include <stdint.h>

// ---- Portas do FDC (controlador primario, drive 0 = A:) ----
#define FDC_DOR    0x3F2   // Digital Output Register
#define FDC_MSR    0x3F4   // Main Status Register
#define FDC_DATA   0x3F5   // Data FIFO
#define FDC_DIR    0x3F7   // Digital Input Register (leitura): bit 7 = disco trocado
#define FDC_CCR    0x3F7   // Configuration Control Register (escrita): taxa de dados

#define SECTOR_SIZE   512
#define MAX_SPT       36              // 2.88M
#define DMA_BUF_SIZE  16384           // >= 18 * 512; alinhado a 16K nunca cruza fronteira de 64K

// Taxa de dados (valor do CCR)
#define RATE_500K  0
#define RATE_300K  1
#define RATE_250K  2

typedef struct {
    uint8_t spt;          // setores por trilha
    uint8_t heads;
    uint8_t rate;         // RATE_*
    uint8_t gap3;         // GAP3 de leitura/gravacao
    uint8_t dstep;        // 1 = disco de 40 trilhas em drive de 80: cada passo vale 2
} Geometry;

// Estado de cada drive
typedef struct {
    Geometry g;
    int ready;        // drive recalibrado e pronto
    int motor;        // motor ligado
    int hold;         // quantos chamadores pedem o motor ligado
    int cur_cyl;      // cilindro fisico atual da cabeca (-1 = desconhecido)
    uint32_t idle;    // tick em que o motor desliga sozinho (0 = nao esta esperando)
    int lastrate;     // indice (em rates[] do probe) da ultima taxa que funcionou
    uint32_t spin_ready;  // tick em que o motor chega na rotacao (o spin-up so e esperado se houver comando)
    int unverified;   // o motor ficou parado: o cache de trilhas so vale se o disquete nao foi trocado
} Unit;

static Unit U[2] = {
    { { 18, 2, RATE_500K, 0x1B, 0 }, 0, 0, 0, -1 },
    { { 18, 2, RATE_500K, 0x1B, 0 }, 0, 0, 0, -1 },
};
static int cu = 0;            // drive escolhido (floppy_select)
#define UN (U[cu])

static int hal_owner  = 0;    // o drive 0 e o disco do sistema (registrado no HAL)
static int fdc_inited = 0;    // o controlador ja levou o reset inicial

// ---- Buffer de DMA: dentro de uma unica pagina de 64 KB e abaixo de 16 MB ----
static uint8_t dma_buf[DMA_BUF_SIZE] __attribute__((aligned(16384)));

// ---- Cache de trilha (2 trilhas, LRU) ----
// O FRFS le um setor por vez. Num disquete de verdade, cada leitura solta custa quase uma volta
// do disco (200 ms), porque o proximo setor ja passou quando o comando seguinte chega.
// Entao, quando pedem poucos setores, lemos a trilha inteira de uma vez e servimos o resto da memoria.
// Sao duas trilhas porque o sistema alterna entre metadados e dados de arquivo: com uma so, uma
// atrapalharia a outra o tempo todo.
#define TC_MAX_SPT  (DMA_BUF_SIZE / SECTOR_SIZE)      // 32 setores: o que cabe no buffer de DMA
#define TC_SLOTS    2

typedef struct {
    int      unit;                                     // drive dono + 1 (0 = vazio; assim a tabela inteira cai no .bss)
    uint32_t track;                                    // trilha (lba / spt)
    uint8_t  spt, heads;                               // geometria com que foi lida
    uint32_t stamp;                                    // ultimo uso (para o LRU)
    uint8_t  buf[TC_MAX_SPT * SECTOR_SIZE];
} TcSlot;

static TcSlot   tc[TC_SLOTS];                          // zerada: nao entra na imagem do kernel
static uint32_t tc_clock = 0;
static int      tc_last_unit = -1;                     // ultima trilha lida (para notar acesso sequencial)
static uint32_t tc_last_track;

static void tc_invalidate(void) {
    for (int i = 0; i < TC_SLOTS; i++) tc[i].unit = 0;
    tc_last_unit = -1;
    U[0].unverified = U[1].unverified = 0;
}

static void delay_ms(uint32_t ms) {
    uint32_t t0 = timer_get_ticks();
    while (timer_get_ticks() - t0 < ms) { }
}

// ---- Espera o MSR atingir (msr & mask) == val, com timeout em ms ----
static int wait_msr(uint8_t mask, uint8_t val, uint32_t ms) {
    uint32_t t0 = timer_get_ticks();
    do {
        if ((inb(FDC_MSR) & mask) == val) return 1;
    } while (timer_get_ticks() - t0 < ms);
    return (inb(FDC_MSR) & mask) == val;
}

static int fdc_send(uint8_t byte) {
    if (!wait_msr(0xC0, 0x80, 500)) return 0;     // RQM=1, DIO=0
    outb(FDC_DATA, byte);
    return 1;
}

static int fdc_recv(uint8_t *byte, uint32_t ms) {
    if (!wait_msr(0xC0, 0xC0, ms)) return 0;      // RQM=1, DIO=1
    *byte = inb(FDC_DATA);
    return 1;
}

// SENSE INTERRUPT STATUS: obrigatorio depois de SEEK/RECALIBRATE/reset
static int fdc_sense_interrupt(uint8_t *st0, uint8_t *cyl) {
    if (!fdc_send(0x08)) return 0;
    if (!fdc_recv(st0, 500)) return 0;
    if (!fdc_recv(cyl, 500)) return 0;
    return 1;
}

// ---- Motor ----
// DOR: bits 0-1 = drive escolhido, bit 2 = ~RESET, bit 3 = DMA/IRQ, bits 4-5 = motores A e B
static void dor_write(void) {
    uint8_t v = (uint8_t)(0x0C | cu | (U[0].motor ? 0x10 : 0) | (U[1].motor ? 0x20 : 0));
    outb(FDC_DOR, v);
}

// Liga o motor sem esperar. O spin-up (500 ms) so e pago quando um comando de verdade vai
// para o drive (motor_wait): quem so le o cache de trilhas ou olha o sinal de troca de disco
// nao precisa esperar o disquete girar.
static void motor_start(void) {
    UN.idle = 0;                              // cancela o desligamento agendado
    if (UN.motor) return;
    UN.motor = 1;
    dor_write();
    UN.spin_ready = timer_get_ticks() + 500;  // spin-up (em hardware real; no QEMU nao faz falta)
}

// Espera so o que falta do spin-up
static void motor_wait(void) {
    int32_t left = (int32_t)(UN.spin_ready - timer_get_ticks());
    if (left > 0) delay_ms((uint32_t)left);
}

static void motor_on(void) {
    motor_start();
    motor_wait();
}

// Sinal de disco trocado (DIR bit 7). Ele aparece assim que o drive e selecionado, sem esperar
// o disquete girar; so damos uns ms de folga se o motor acabou de ser ligado.
static int disk_changed_line(void) {
    int was_on = UN.motor;
    motor_start();
    if (!was_on) delay_ms(3);
    return (inb(FDC_DIR) & 0x80) ? 1 : 0;
}

// O motor nao desliga na hora: fica ligado mais 3 s (floppy_tick, chamado pelo timer, desliga).
// Assim comandos em sequencia nao pagam o spin-up de 500 ms a cada vez.
static void motor_off(void) {
    if (UN.hold > 0) return;
    UN.idle = timer_get_ticks() + 3000;
    if (!UN.idle) UN.idle = 1;
}

void floppy_tick(uint32_t now) {
    for (int u = 0; u < 2; u++) {
        if (U[u].idle && U[u].hold <= 0 && (int32_t)(now - U[u].idle) >= 0) {
            U[u].idle = 0;
            if (U[u].motor) { U[u].motor = 0; dor_write(); }
            // Parado um tempo: o disquete pode ter sido trocado. O cache nao e jogado fora; na
            // proxima leitura o sinal de troca de disco diz se ainda vale (verify_cache).
            U[u].unverified = 1;
        }
    }
}

void floppy_hold(int on) {
    if (on) { UN.hold++; motor_start(); }
    else {
        if (UN.hold > 0) UN.hold--;
        motor_off();
    }
}

// ---- RECALIBRATE: cabeca para a trilha 0 (ate 2 tentativas: o FDC da no maximo 79 passos) ----
static int fdc_recalibrate(void) {
    motor_wait();
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!fdc_send(0x07) || !fdc_send((uint8_t)cu)) return 0;
        uint8_t st0 = 0, cyl = 0;
        wait_msr((uint8_t)(1 << cu), 0x00, 1500);   // espera o drive terminar de mover
        delay_ms(15);
        if (!fdc_sense_interrupt(&st0, &cyl)) return 0;
        if ((st0 & 0xE0) == 0x20 && cyl == 0) { UN.cur_cyl = 0; return 1; }   // Seek End, trilha 0
    }
    UN.cur_cyl = -1;
    return 0;
}

// ---- SEEK para o cilindro logico 'cyl' ----
static int fdc_seek(int cyl, int head) {
    int phys = UN.g.dstep ? cyl * 2 : cyl;
    if (UN.cur_cyl == phys) return 1;
    motor_wait();
    if (UN.cur_cyl < 0) fdc_recalibrate();      // posicao desconhecida (depois de reset): comeca da trilha 0
    if (UN.cur_cyl == phys) return 1;
    if (!fdc_send(0x0F) || !fdc_send((uint8_t)((head << 2) | cu)) || !fdc_send((uint8_t)phys)) return 0;
    wait_msr((uint8_t)(1 << cu), 0x00, 1500);          // espera o movimento acabar
    delay_ms(15);                        // assentamento da cabeca
    uint8_t st0 = 0, pcn = 0;
    if (!fdc_sense_interrupt(&st0, &pcn)) return 0;
    if ((st0 & 0xE0) != 0x20 || pcn != (uint8_t)phys) { UN.cur_cyl = -1; return 0; }
    UN.cur_cyl = phys;
    return 1;
}

// ---- Programa o canal 2 do DMA (8237) ----
static void dma_setup(uint32_t bytes, int write_to_fdc) {
    uint32_t addr  = (uint32_t)dma_buf;
    uint16_t count = (uint16_t)(bytes - 1);

    outb(0x0A, 0x06);                  // mascara canal 2
    outb(0x0C, 0x00);                  // reseta flip-flop
    outb(0x0B, write_to_fdc ? 0x4A : 0x46);   // 0x46 = leitura (FDC->RAM), 0x4A = escrita (RAM->FDC)
    outb(0x04, (uint8_t)(addr & 0xFF));
    outb(0x04, (uint8_t)((addr >> 8) & 0xFF));
    outb(0x81, (uint8_t)((addr >> 16) & 0xFF));
    outb(0x05, (uint8_t)(count & 0xFF));
    outb(0x05, (uint8_t)((count >> 8) & 0xFF));
    outb(0x0A, 0x02);                  // desmascara canal 2
}

static void lba_to_chs(uint32_t lba, int *cyl, int *head, int *sector) {
    uint32_t spt = UN.g.spt, hd = UN.g.heads;
    uint32_t track = lba / spt;
    *sector = (int)(lba % spt) + 1;
    *head   = (int)(track % hd);
    *cyl    = (int)(track / hd);
}

static void fdc_specify(void) {
    fdc_send(0x03);
    fdc_send(0xDF);        // SRT / HUT
    fdc_send(0x02);        // HLT, bit0 = 0: modo DMA
}

// Reset do controlador (tambem ao perder a sincronia)
static void fdc_reset(void) {
    outb(FDC_DOR, 0x00);
    delay_ms(10);
    U[0].motor = U[1].motor = 0;             // o reset desliga tudo
    U[0].idle = U[1].idle = 0;
    dor_write();
    outb(FDC_CCR, UN.g.rate);
    // depois do reset o FDC gera 4 "interrupcoes" (uma por unidade): limpar
    for (int i = 0; i < 4; i++) {
        uint8_t st0, cyl;
        fdc_sense_interrupt(&st0, &cyl);
    }
    fdc_specify();
    U[0].cur_cyl = U[1].cur_cyl = -1;
    tc_invalidate();
    fdc_inited = 1;
}

// ---- Transfere ate o fim da trilha corrente. Devolve setores transferidos (>0) ou <0 ----
//   -1 erro de leitura/gravacao   -2 controlador travado   -3 protegido contra gravacao
static int rx_timeout = 3000;     // espera pelo resultado (o probe usa um tempo menor)
static uint8_t last_st1;          // ultimo ST1 visto: diz se vale a pena tentar de novo

static int fdc_transfer_track(uint32_t lba, uint32_t count, uint8_t *buf, int do_write) {
    int cyl, head, sector;
    lba_to_chs(lba, &cyl, &head, &sector);
    motor_wait();

    uint32_t room = (uint32_t)(UN.g.spt - sector + 1);       // setores restantes nesta trilha
    uint32_t n = count < room ? count : room;
    if (n * SECTOR_SIZE > DMA_BUF_SIZE) n = DMA_BUF_SIZE / SECTOR_SIZE;

    if (!fdc_seek(cyl, head)) return -1;

    if (do_write)
        for (uint32_t i = 0; i < n * SECTOR_SIZE; i++) dma_buf[i] = buf[i];

    dma_setup(n * SECTOR_SIZE, do_write);

    fdc_send(do_write ? 0x45 : 0x66);       // WRITE DATA (MFM) / READ DATA (MFM, SK)
    fdc_send((uint8_t)((head << 2) | cu));  // drive, cabeca
    fdc_send((uint8_t)cyl);
    fdc_send((uint8_t)head);
    fdc_send((uint8_t)sector);
    fdc_send(2);                            // 512 bytes por setor
    fdc_send((uint8_t)(sector + n - 1));    // EOT: ultimo setor desta transferencia
    fdc_send(UN.g.gap3);
    fdc_send(0xFF);                         // DTL

    uint8_t st0, st1, st2, rc, rh, rs, rn;
    if (!fdc_recv(&st0, rx_timeout)) return -2;   // sem resultado: controlador travado
    fdc_recv(&st1, 500); fdc_recv(&st2, 500);
    last_st1 = st1;
    fdc_recv(&rc, 500);  fdc_recv(&rh, 500);  fdc_recv(&rs, 500); fdc_recv(&rn, 500);

    if (do_write && (st1 & 0x02)) return -3;                // Not Writable
    if ((st0 & 0xC0) != 0 || st1 != 0 || st2 != 0) return -1;

    if (!do_write)
        for (uint32_t i = 0; i < n * SECTOR_SIZE; i++) buf[i] = dma_buf[i];
    return (int)n;
}

static TcSlot *tc_lookup(uint32_t track) {
    for (int i = 0; i < TC_SLOTS; i++)
        if (tc[i].unit == cu + 1 && tc[i].track == track &&
            tc[i].spt == UN.g.spt && tc[i].heads == UN.g.heads) return &tc[i];
    return 0;
}

// Slot vazio ou, se nao houver, o menos usado recentemente
static TcSlot *tc_victim(void) {
    for (int i = 0; i < TC_SLOTS; i++)
        if (tc[i].unit == 0) return &tc[i];
    return tc[0].stamp <= tc[1].stamp ? &tc[0] : &tc[1];
}

// Le a trilha inteira para o slot. 'attempts' tentativas, como no caminho normal.
static int tc_load(TcSlot *s, uint32_t track, int attempts) {
    uint32_t spt = UN.g.spt;
    s->unit = 0;                                       // enquanto le, o slot nao vale
    for (int a = 0; a < attempts; a++) {
        int done = fdc_transfer_track(track * spt, spt, s->buf, 0);
        if (done == (int)spt) {
            s->unit = cu + 1; s->track = track; s->spt = (uint8_t)spt; s->heads = UN.g.heads;
            s->stamp = ++tc_clock;
            return 1;
        }
        if (done == -2) { fdc_reset(); UN.motor = 0; motor_on(); }
        fdc_recalibrate();
        // Setor nao encontrado / sem marca de endereco = formato diferente: repetir nao adianta
        if (done == -1 && (last_st1 & 0x05)) break;
    }
    return 0;
}

// Depois de uma pausa com o motor parado, confere o sinal de troca de disco antes de confiar
// no cache. Trocou: joga fora as trilhas desta unidade e perde a posicao da cabeca.
static void verify_cache(void) {
    if (!UN.unverified) return;
    UN.unverified = 0;
    if (disk_changed_line()) {
        for (int k = 0; k < TC_SLOTS; k++)
            if (tc[k].unit == cu + 1) tc[k].unit = 0;
        tc_last_unit = -1;
        UN.cur_cyl = -1;
    }
}

// Tenta servir (parte de) uma leitura pelo cache de trilha. Devolve quantos setores copiou (0 = nao deu).
static int tc_read(uint32_t lba, uint32_t count, uint8_t *buf) {
    uint32_t spt = UN.g.spt;
    if (spt > TC_MAX_SPT) return 0;
    verify_cache();
    uint32_t track = lba / spt, sector = lba % spt;

    TcSlot *s = tc_lookup(track);
    if (!s) {
        int sequential = (tc_last_unit == cu && track == tc_last_track + 1);
        s = tc_victim();
        if (!tc_load(s, track, 3)) return 0;           // deixa o caminho normal tentar e reportar o erro
        // Leitura sequencial comecando numa trilha par: a outra face do mesmo cilindro e a proxima
        // a ser pedida e nao custa seek, so a troca de cabeca. Adianta (uma tentativa so; se falhar, tudo bem).
        if (sequential && UN.g.heads == 2 && (track & 1) == 0 && !tc_lookup(track + 1)) {
            TcSlot *v = tc_victim();
            if (v != s) tc_load(v, track + 1, 1);
        }
    }
    s->stamp = ++tc_clock;
    tc_last_unit = cu; tc_last_track = track;

    uint32_t n = spt - sector;
    if (n > count) n = count;
    for (uint32_t i = 0; i < n * SECTOR_SIZE; i++) buf[i] = s->buf[sector * SECTOR_SIZE + i];
    return (int)n;
}

// ---- Leitura/gravacao de 'count' setores, com ate 3 tentativas por trilha ----
static int fdc_rw(uint32_t lba, uint32_t count, uint8_t *buf, int do_write) {
    motor_start();                              // o spin-up so e esperado se precisar mesmo do drive
    int rc = 0;
    while (count > 0) {
        // Leitura curta ou que comeca no meio da trilha: passa pelo cache de trilha.
        // Leitura de trilha inteira alinhada vai direto (nao vale a copia extra).
        if (!do_write && (count < UN.g.spt || lba % UN.g.spt != 0)) {
            int got = tc_read(lba, count, buf);
            if (got > 0) {
                lba   += (uint32_t)got;
                buf   += (uint32_t)got * SECTOR_SIZE;
                count -= (uint32_t)got;
                continue;
            }
        }
        int done = -1;
        for (int attempt = 0; attempt < 3; attempt++) {
            done = fdc_transfer_track(lba, count, buf, do_write);
            if (done > 0 || done == -3) break;
            if (done == -2) { fdc_reset(); UN.motor = 0; motor_on(); }   // controlador travado
            fdc_recalibrate();                  // ressincroniza a cabeca
        }
        if (done <= 0) { rc = (done == -3) ? FLOPPY_ERR_WPROTECT : -1; break; }
        if (do_write) {
            // mantem o cache coerente com o que acabou de ir para o disco
            TcSlot *w = tc_lookup(lba / UN.g.spt);
            if (w) {
                uint32_t off = (lba % UN.g.spt) * SECTOR_SIZE;
                for (uint32_t i = 0; i < (uint32_t)done * SECTOR_SIZE; i++) w->buf[off + i] = buf[i];
            }
        }
        lba   += (uint32_t)done;
        buf   += (uint32_t)done * SECTOR_SIZE;
        count -= (uint32_t)done;
    }
    motor_off();
    return rc;
}

// ---- CMOS: tipo do drive escolhido (A = nibble alto, B = nibble baixo) ----
int floppy_cmos_type(void) {
    outb(0x70, 0x10);
    uint8_t v = inb(0x71);
    return (cu == 0 ? (v >> 4) : v) & 0x0F;
}

int floppy_select(int unit) {
    if (unit < 0 || unit > 1) return -1;
    cu = unit;
    if (fdc_inited) {
        outb(FDC_CCR, UN.g.rate);
        dor_write();
    }
    return 0;
}

int floppy_unit_present(int unit) {
    int save = cu;
    cu = unit;
    int t = floppy_cmos_type();
    cu = save;
    return t != 0;
}

// ---- Inicializacao do controlador ----
static int controller_init(void) {
    UN.g.spt = 18; UN.g.heads = 2; UN.g.rate = RATE_500K; UN.g.gap3 = 0x1B; UN.g.dstep = 0;
    UN.cur_cyl = -1;
    tc_invalidate();
    if (!fdc_inited) fdc_reset();           // o reset e do controlador inteiro: so na primeira vez
    else { outb(FDC_CCR, UN.g.rate); dor_write(); }
    motor_on();
    int ok = fdc_recalibrate();
    motor_off();
    UN.ready = ok;
    return ok ? 0 : -1;
}

// ---- API: disco do sistema (HAL) ----
int floppy_init(void) {
    int save = cu;
    floppy_select(0);
    int rc = controller_init();
    floppy_select(save);
    return rc;
}

// Leitura/gravacao no drive escolhido por floppy_select() (usadas pela unidade removivel A:/B:)
int floppy_read_sel(uint32_t lba, uint16_t count, uint8_t *buf) {
    return UN.ready ? fdc_rw(lba, count, buf, 0) : -1;
}

int floppy_write_sel(uint32_t lba, uint16_t count, const uint8_t *buf) {
    return UN.ready ? fdc_rw(lba, count, (uint8_t *)buf, 1) : -1;
}

// O HAL (disco do sistema) sempre fala com o drive 0, qualquer que seja o escolhido
int floppy_read(uint32_t lba, uint16_t count, uint8_t *buf) {
    int save = cu;
    floppy_select(0);
    int rc = U[0].ready ? fdc_rw(lba, count, buf, 0) : -1;
    floppy_select(save);
    return rc;
}

int floppy_write(uint32_t lba, uint16_t count, const uint8_t *buf) {
    int save = cu;
    floppy_select(0);
    int rc = U[0].ready ? fdc_rw(lba, count, (uint8_t *)buf, 1) : -1;
    floppy_select(save);
    return rc;
}

// ---- API: unidade removivel ----
int floppy_attach(void) {
    if (cu == 0 && hal_owner) return FLOPPY_ERR_SYSTEM;
    if (UN.ready) return 0;
    if (floppy_cmos_type() == 0) return FLOPPY_ERR_NOCTRL;   // a BIOS nao ve drive nenhum
    return controller_init() == 0 ? 0 : FLOPPY_ERR_NOCTRL;
}

// Tenta ler o setor 0 em cada taxa de dados e fica com a que funcionar
int floppy_probe(void) {
    if (cu == 0 && hal_owner) return FLOPPY_ERR_SYSTEM;
    if (!UN.ready && floppy_attach() != 0) return FLOPPY_ERR_NOCTRL;

    static const uint8_t rates[3] = { RATE_500K, RATE_250K, RATE_300K };
    int first = UN.lastrate;                   // comeca pela taxa que funcionou da ultima vez
    static uint8_t tmp[SECTOR_SIZE];
    int found = 0;

    tc_invalidate();
    floppy_hold(1);
    rx_timeout = 1200;                         // sem disco nao vale esperar 3 s por taxa
    for (int n = 0; n < 3 && !found; n++) {
        int i = (first + n) % 3;
        UN.g.rate  = rates[i];
        UN.g.spt   = 18; UN.g.heads = 2;
        UN.g.dstep = (rates[i] == RATE_300K);                      // 360K em drive de 1.2M
        UN.g.gap3  = (rates[i] == RATE_500K) ? 0x1B : 0x2A;
        outb(FDC_CCR, UN.g.rate);
        // Na primeira taxa a cabeca ja costuma estar na trilha 0: poupa um recalibrate
        if (n > 0 || UN.cur_cyl != 0) { UN.cur_cyl = -1; fdc_recalibrate(); }
        // Le a trilha 0 inteira ja para o cache: o mount logo depois nao precisa ler de novo
        TcSlot *s = (UN.g.spt <= TC_MAX_SPT) ? tc_victim() : 0;
        int ok = 0;
        int r = -1;
        if (s) {
            s->unit = 0;
            r = fdc_transfer_track(0, UN.g.spt, s->buf, 0);
            if (r == (int)UN.g.spt) {
                s->unit = cu + 1; s->track = 0; s->spt = (uint8_t)UN.g.spt; s->heads = UN.g.heads;
                s->stamp = ++tc_clock;
                ok = 1;
            }
        }
        // Disco com menos setores por trilha (720K): cai para a leitura de um setor so.
        // Se o controlador nem respondeu (-2), nao adianta esperar de novo.
        if (!ok && r != -2) {
            if (fdc_transfer_track(0, 1, tmp, 0) > 0) ok = 1;
        } else if (!ok) fdc_reset();
        if (ok) { found = 1; UN.lastrate = i; }
    }
    rx_timeout = 3000;
    floppy_hold(0);
    if (!found) { UN.g.rate = RATE_500K; UN.g.dstep = 0; UN.g.gap3 = 0x1B; outb(FDC_CCR, UN.g.rate); return -1; }
    return 0;
}

// Geometria lida do BPB. Disco de 40 trilhas (360K) num drive de 80: cada passo da cabeca
// precisa valer 2, senao so a trilha 0 le direito.
int floppy_set_geometry(uint8_t spt, uint8_t heads, uint32_t total_sectors) {
    if (spt < 1 || spt > MAX_SPT || heads < 1 || heads > 2) return -1;
    uint32_t cyls = total_sectors / ((uint32_t)spt * heads);
    uint8_t dstep = (cyls && cyls <= 45 && floppy_cmos_type() != 1) ? 1 : 0;
    // Mesma geometria que o probe ja deixou: o cache e a posicao da cabeca continuam valendo
    if (UN.g.spt == spt && UN.g.heads == heads && UN.g.dstep == dstep) return 0;
    UN.g.spt = spt;
    UN.g.heads = heads;
    UN.g.dstep = dstep;
    tc_invalidate();
    UN.cur_cyl = -1;                           // muda o valor do passo: recalibra no proximo seek
    return 0;
}

// Capacidade provavel do disquete que acabou de ser detectado (KB), pela taxa e pelo tipo do drive.
// Serve para formatar um disquete cujo setor 0 nao diz o tamanho.
int floppy_media_kb(void) {
    int t = floppy_cmos_type();
    switch (UN.g.rate) {
        case RATE_500K: return t == 2 ? 1200 : 1440;
        case RATE_300K: return 360;
        default:        return t == 1 ? 360 : 720;      // 250 kbps
    }
}

// Bit 7 do DIR: o disco foi retirado/trocado. So se limpa com um passo da cabeca,
// entao recalibramos depois de detectar (se nao houver disco o bit continua ligado).
int floppy_media_changed(void) {
    if ((cu == 0 && hal_owner) || !UN.ready) return 0;
    int changed = disk_changed_line();
    UN.unverified = 0;                         // quem pergunta ja verificou
    if (changed) {
        outb(FDC_CCR, UN.g.rate);
        fdc_recalibrate();
        UN.cur_cyl = -1;
        tc_invalidate();                       // disquete novo: o cache nao vale mais
    }
    motor_off();
    return changed;
}

// ---- Registro no HAL de storage ----
static int floppy_hal_init(void) { hal_owner = 1; return floppy_init(); }

static StorageDriver floppy_drv = {
    "Floppy (FDC)", floppy_hal_init, floppy_read, floppy_write
};
void floppy_register(void) { storage_register(&floppy_drv); }
