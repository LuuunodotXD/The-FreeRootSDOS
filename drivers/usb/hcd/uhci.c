// uhci.c -- controlador USB UHCI (Intel PIIX3/4, VIA, SiS, e os "companheiros" de EHCI antigos)
//
// Registradores por porta de I/O (BAR4). Tudo por polling, como no ohci.c.
// Lista de frames (1024 entradas) -> fila de endpoints de interrupcao (QHs) -> QH de controle.
// Diferenca importante pro OHCI: cada TD e UM pacote, entao as transferencias de controle
// sao quebradas em pacotes de ep0_mps bytes, com o toggle alternando na mao.
#include "usb.h"
#include "pci.h"
#include "idt.h"
#ifndef USB_HOST_TEST
#include "io.h"
#endif

// ---- registradores ----
#define UR_CMD     0x00
#define UR_STS     0x02
#define UR_INTR    0x04
#define UR_FRNUM   0x06
#define UR_FRBASE  0x08
#define UR_SOF     0x0C
#define UR_PORT    0x10

#define CMD_RS      0x01
#define CMD_HCRESET 0x02
#define CMD_GRESET  0x04
#define CMD_CF      0x40
#define CMD_MAXP    0x80

#define PT_CCS   0x0001
#define PT_CSC   0x0002
#define PT_PE    0x0004
#define PT_PEC   0x0008
#define PT_RES1  0x0080      // sempre 1 em portas que existem
#define PT_LSDA  0x0100
#define PT_PR    0x0200
#define PT_RWC   (PT_CSC | PT_PEC)

// ---- estruturas DMA ----
typedef struct { uint32_t link, elem, r0, r1; } __attribute__((aligned(16))) UQh;
typedef struct { uint32_t link, st, token, buf; } __attribute__((aligned(16))) UTd;

#define LP_T   1u            // terminate
#define LP_Q   2u            // aponta pra QH
#define LP_VF  4u            // profundidade primeiro

#define ST_ACTIVE (1u << 23)
#define ST_ERR3   (3u << 27)
#define ST_LS     (1u << 26)
#define ST_SPD    (1u << 29)
#define ST_ERRS   0x760000u  // stalled, buffer, babble, crc/timeout, bitstuff (NAK nao conta)

#define PID_SETUP 0x2D
#define PID_IN    0x69
#define PID_OUT   0xE1

#define MAX_INT    6
#define INT_BUF    64
#define CTL_BUF    256
#define MAX_CTL_TD 40

typedef struct {
    UQh     ctl_qh;
    UQh     int_qh[MAX_INT];
    UTd     ctl_td[MAX_CTL_TD];
    UTd     int_td[MAX_INT];
    uint8_t ctl_buf[CTL_BUF];
    uint8_t setup[8];
    uint8_t int_buf[MAX_INT][INT_BUF];
} UhciDma;

typedef struct {
    uint16_t io;
    uint32_t *frames;
    UhciDma  *dma;
    int      nports;
    uint8_t  port_dirty[8];
    struct {
        UsbDev  *dev;
        UsbIntCb cb;
        void    *ctx;
        uint8_t  ep, tog, len;
    } ints[MAX_INT];
    UsbHcd hcd;
} Uhci;

static Uhci uhci_pool[4];
static int  uhci_n = 0;

#ifdef USB_HOST_TEST
extern uint32_t uhci_in(int size, int off);
extern void     uhci_out(int size, int off, uint32_t v);
static inline uint16_t in16(Uhci *u, int off)  { (void)u; return (uint16_t)uhci_in(2, off); }
static inline void out16(Uhci *u, int off, uint16_t v) { (void)u; uhci_out(2, off, v); }
static inline void out32(Uhci *u, int off, uint32_t v) { (void)u; uhci_out(4, off, v); }
static inline void out8 (Uhci *u, int off, uint8_t v)  { (void)u; uhci_out(1, off, v); }
#else
static inline uint16_t in16(Uhci *u, int off)  { return inw(u->io + off); }
static inline void out16(Uhci *u, int off, uint16_t v) { outw(u->io + off, v); }
static inline void out32(Uhci *u, int off, uint32_t v) { outl(u->io + off, v); }
static inline void out8 (Uhci *u, int off, uint8_t v)  { outb(u->io + off, v); }
#endif

static inline uint32_t phys(const void *p) { return (uint32_t)(uintptr_t)p; }

static uint32_t td_token(int pid, int addr, int ep, int tog, int len) {
    return (uint32_t)pid | ((uint32_t)addr << 8) | ((uint32_t)ep << 15) | ((uint32_t)tog << 19)
         | ((uint32_t)(len ? len - 1 : 0x7FF) << 21);
}
static int td_actlen(uint32_t st)   { return (int)((st + 1) & 0x7FF); }
static int td_maxlen(uint32_t tok)  { return (int)(((tok >> 21) + 1) & 0x7FF); }

// ----------------------------------------------------------------
// Transferencia de controle
// ----------------------------------------------------------------

// Pausa as filas de interrupcao enquanto uma transferencia de controle roda, e depois
// religa as que ainda tem TD ativo. Assim o agendamento durante o controle e sempre o mais
// simples possivel (so o QH de controle), mesmo com teclado/mouse ja armados: ao enumerar
// um segundo dispositivo, o QEMU nao respondia com a leitura do primeiro armada.
static void ints_pause(Uhci *u) {
    int any = 0;
    for (int j = 0; j < MAX_INT; j++)
        if (u->ints[j].dev) { u->dma->int_qh[j].elem = LP_T; any = 1; }
    if (any) timer_sleep(2);                       // deixa o controlador largar o que estava lendo
}
static void ints_resume(Uhci *u) {
    for (int j = 0; j < MAX_INT; j++)
        if (u->ints[j].dev && (u->dma->int_td[j].st & ST_ACTIVE))
            u->dma->int_qh[j].elem = phys(&u->dma->int_td[j]);
}

static int uhci_control_run(UsbHcd *h, UsbDev *d, const uint8_t *setup, void *data, int len) {
    Uhci *u = h->priv;
    UhciDma *D = u->dma;
    if (len > CTL_BUF) return -1;
    int in = (setup[0] & 0x80) != 0;
    int mps = d->ep0_mps;
    uint32_t base = ST_ACTIVE | ST_ERR3 | (d->speed == USB_LOW ? ST_LS : 0);

    for (int i = 0; i < 8; i++) D->setup[i] = setup[i];
    if (!in) for (int i = 0; i < len; i++) D->ctl_buf[i] = ((uint8_t *)data)[i];

    // Monta a cadeia: SETUP, pacotes de dados, STATUS
    int n = 0;
    UTd *t = D->ctl_td;
    t[n].st = base; t[n].token = td_token(PID_SETUP, d->addr, 0, 0, 8); t[n].buf = phys(D->setup); n++;
    int first_data = n;
    int tog = 1, off = 0;
    while (off < len) {
        int chunk = len - off < mps ? len - off : mps;
        if (n >= MAX_CTL_TD - 1) return -1;
        t[n].st = base | (in ? ST_SPD : 0);
        t[n].token = td_token(in ? PID_IN : PID_OUT, d->addr, 0, tog, chunk);
        t[n].buf = phys(D->ctl_buf) + off;
        off += chunk; tog ^= 1; n++;
    }
    int sidx = n;                                          // STATUS: sentido oposto, DATA1
    t[n].st = base;
    t[n].token = td_token((len > 0 && in) ? PID_OUT : PID_IN, d->addr, 0, 1, 0);
    t[n].buf = 0; n++;
    for (int i = 0; i < n; i++) t[i].link = (i + 1 < n) ? (phys(&t[i + 1]) | LP_VF) : LP_T;

    D->ctl_qh.elem = phys(&t[0]);                          // publicar por ultimo

    uint32_t t0 = timer_get_ticks();
    int done = 0, err = 0, fixed = 0;
    while (timer_get_ticks() - t0 < 500) {
        if (!(t[sidx].st & ST_ACTIVE)) { done = 1; break; }
        for (int i = 0; i < n; i++)
            if (!(t[i].st & ST_ACTIVE) && (t[i].st & ST_ERRS)) { err = 1; break; }
        if (err) break;
        // Pacote curto nos dados (SPD): o controlador para a fila ali, e dependendo do chip
        // o ponteiro do QH fica preso nesse TD. Em qualquer caso, manda a fila pro STATUS,
        // senao ela ficaria esperando pacotes de dados que nunca vem.
        if (in && !fixed) {
            for (int i = first_data; i < sidx; i++) {
                if (!(t[i].st & ST_ACTIVE) && td_actlen(t[i].st) < td_maxlen(t[i].token)) {
                    fixed = 1;
                    D->ctl_qh.elem = LP_T;
                    timer_sleep(2);                         // deixa o controlador largar a fila
                    for (int k = i + 1; k < sidx; k++) t[k].st &= ~ST_ACTIVE;
                    if (t[sidx].st & ST_ACTIVE) D->ctl_qh.elem = phys(&t[sidx]);
                    break;
                }
            }
        }
    }

    int ret = -1;
    if (done && !err) {
        ret = 0;
        for (int i = 0; i < n; i++) if (t[i].st & ST_ERRS) { ret = -1; break; }
        if (ret == 0) {
            int got = 0;
            if (in) {
                for (int i = first_data; i < sidx; i++) {
                    int a = td_actlen(t[i].st);
                    got += a;
                    if (a < td_maxlen(t[i].token)) break;   // curto: acabou
                }
                if (got > len) got = len;
                for (int i = 0; i < got; i++) ((uint8_t *)data)[i] = D->ctl_buf[i];
            } else {
                got = len;
            }
            ret = got;
        }
    }
    D->ctl_qh.elem = LP_T;
    timer_sleep(1);
    return ret;
}

static int uhci_control(UsbHcd *h, UsbDev *d, const uint8_t *setup, void *data, int len) {
    Uhci *u = h->priv;
    ints_pause(u);
    int r = uhci_control_run(h, d, setup, data, len);
    ints_resume(u);
    return r;
}

// ----------------------------------------------------------------
// Endpoints de interrupcao
// ----------------------------------------------------------------

static void int_arm(Uhci *u, int j) {
    UhciDma *D = u->dma;
    UTd *t = &D->int_td[j];
    t->link  = LP_T;
    t->token = td_token(PID_IN, u->ints[j].dev->addr, u->ints[j].ep, u->ints[j].tog, u->ints[j].len);
    t->buf   = phys(D->int_buf[j]);
    t->st    = ST_ACTIVE | ST_ERR3 | ST_SPD | (u->ints[j].dev->speed == USB_LOW ? ST_LS : 0);
    D->int_qh[j].elem = phys(t);
}

static int uhci_int_start(UsbHcd *h, UsbDev *d, int ep, int mps, int interval,
                          UsbIntCb cb, void *ctx) {
    (void)interval;
    Uhci *u = h->priv;
    int j;
    for (j = 0; j < MAX_INT; j++) if (!u->ints[j].dev) break;
    if (j == MAX_INT) return -1;
    if (mps > INT_BUF) mps = INT_BUF;
    if (mps < 1) return -1;
    u->ints[j].dev = d; u->ints[j].cb = cb; u->ints[j].ctx = ctx;
    u->ints[j].ep = (uint8_t)(ep & 15); u->ints[j].tog = 0; u->ints[j].len = (uint8_t)mps;
    int_arm(u, j);
    return 0;
}

static void uhci_dev_gone(UsbHcd *h, UsbDev *d) {
    Uhci *u = h->priv;
    for (int j = 0; j < MAX_INT; j++) {
        if (u->ints[j].dev == d) {
            u->dma->int_qh[j].elem = LP_T;
            u->dma->int_td[j].st = 0;
            u->ints[j].dev = 0;
        }
    }
}

static void int_service(Uhci *u) {
    UhciDma *D = u->dma;
    for (int j = 0; j < MAX_INT; j++) {
        if (!u->ints[j].dev) continue;
        UTd *t = &D->int_td[j];
        if (t->st & ST_ACTIVE) continue;                     // ainda NAK: nada novo
        uint32_t st = t->st;
        int got = (st & ST_ERRS) ? -1 : td_actlen(st);
        uint8_t tmp[INT_BUF];
        for (int i = 0; i < got && i < INT_BUF; i++) tmp[i] = D->int_buf[j][i];
        UsbIntCb cb = u->ints[j].cb; void *ctx = u->ints[j].ctx;
        if (got >= 0) u->ints[j].tog ^= 1;
        int_arm(u, j);
        if (got >= 0 && cb) cb(ctx, tmp, got);
    }
}

// ----------------------------------------------------------------
// Portas
// ----------------------------------------------------------------

static void port_set(Uhci *u, int p, uint16_t bits) {
    out16(u, UR_PORT + 2 * p, (uint16_t)((in16(u, UR_PORT + 2 * p) & ~PT_RWC) | bits));
}
static void port_clear(Uhci *u, int p, uint16_t bits) {
    out16(u, UR_PORT + 2 * p, (uint16_t)(in16(u, UR_PORT + 2 * p) & ~PT_RWC & ~bits));
}

static void port_connect(Uhci *u, int p) {
    timer_sleep(100);                                  // debounce
    port_set(u, p, PT_PR);                             // reset de porta (>= 50 ms)
    timer_sleep(50);
    port_clear(u, p, PT_PR);
    timer_sleep(10);
    uint16_t st = in16(u, UR_PORT + 2 * p);
    if (!(st & PT_CCS)) return;
    port_set(u, p, PT_PE | PT_RWC);                    // habilita e limpa os avisos de mudanca
    uint32_t t0 = timer_get_ticks();
    while (!(in16(u, UR_PORT + 2 * p) & PT_PE) && timer_get_ticks() - t0 < 50) timer_sleep(1);
    st = in16(u, UR_PORT + 2 * p);
    if (!(st & PT_PE)) return;
    timer_sleep(10);                                   // recuperacao pos-reset
    usb_attach(&u->hcd, (st & PT_LSDA) ? USB_LOW : USB_FULL, p);
}

static void uhci_poll(UsbHcd *h) {
    Uhci *u = h->priv;
    for (int p = 0; p < u->nports; p++) {
        uint16_t st = in16(u, UR_PORT + 2 * p);
        if (st & PT_CSC) {
            port_set(u, p, PT_CSC);                    // escrever 1 limpa
            u->port_dirty[p] = 1;
        }
    }
    for (int p = 0; p < u->nports; p++) {
        if (!u->port_dirty[p]) continue;
        u->port_dirty[p] = 0;
        usb_detach(h, p);
        if (in16(u, UR_PORT + 2 * p) & PT_CCS) port_connect(u, p);
    }
    int_service(u);
}

// ----------------------------------------------------------------
// Inicializacao
// ----------------------------------------------------------------

UsbHcd *uhci_start(uint16_t io) {
    if (uhci_n >= 4) return 0;
    Uhci *u = &uhci_pool[uhci_n];
    u->io = io;
    u->dma = usb_dma_alloc(sizeof(UhciDma), 16);
    u->frames = usb_dma_alloc(4096, 4096);
    if (!u->dma || !u->frames) return 0;
    UhciDma *D = u->dma;

    // Para o controlador, reset global (50 ms) e reset do host
    out16(u, UR_CMD, 0);
    timer_sleep(2);
    out16(u, UR_CMD, CMD_GRESET);
    timer_sleep(50);
    out16(u, UR_CMD, 0);
    timer_sleep(10);
    out16(u, UR_CMD, CMD_HCRESET);
    uint32_t t0 = timer_get_ticks();
    while ((in16(u, UR_CMD) & CMD_HCRESET) && timer_get_ticks() - t0 < 100) timer_sleep(1);
    if (in16(u, UR_CMD) & CMD_HCRESET) { usb_log("UHCI: reset do controlador nao terminou", 0); return 0; }
    out16(u, UR_INTR, 0);                              // sem interrupcoes: so polling
    out16(u, UR_STS, 0x3F);

    // Fila: lista de frames -> QHs de interrupcao -> QH de controle
    D->ctl_qh.link = LP_T; D->ctl_qh.elem = LP_T;
    for (int j = 0; j < MAX_INT; j++) {
        D->int_qh[j].link = ((j + 1 < MAX_INT) ? phys(&D->int_qh[j + 1]) : phys(&D->ctl_qh)) | LP_Q;
        D->int_qh[j].elem = LP_T;
    }
    for (int i = 0; i < 1024; i++) u->frames[i] = phys(&D->int_qh[0]) | LP_Q;

    out16(u, UR_FRNUM, 0);
    out32(u, UR_FRBASE, phys(u->frames));
    out8 (u, UR_SOF, 0x40);
    out16(u, UR_CMD, CMD_RS | CMD_CF | CMD_MAXP);
    timer_sleep(10);

    // Quantas portas? Cada uma tem o bit 7 sempre ligado; o fim e 0xFFFF ou bit 7 zerado
    u->nports = 0;
    while (u->nports < 8) {
        uint16_t v = in16(u, UR_PORT + 2 * u->nports);
        if (v == 0xFFFF || !(v & PT_RES1)) break;
        u->nports++;
    }

    u->hcd.name      = "UHCI";
    u->hcd.priv      = u;
    u->hcd.control   = uhci_control;
    u->hcd.int_start = uhci_int_start;
    u->hcd.dev_gone  = uhci_dev_gone;
    u->hcd.poll      = uhci_poll;
    uhci_n++;
    if (usb_hcd_register(&u->hcd) < 0) return 0;

    for (int p = 0; p < u->nports; p++)
        if (in16(u, UR_PORT + 2 * p) & PT_CCS) u->port_dirty[p] = 1;
    uhci_poll(&u->hcd);
    return &u->hcd;
}

void uhci_probe(uint8_t bus, uint8_t slot, uint8_t func) {
    uint32_t bar4 = pci_read32(bus, slot, func, 0x20);
    if (!(bar4 & 1)) return;                           // UHCI usa porta de I/O
    // Tira o controle da BIOS: limpa os avisos de SMI do "legacy support" (config 0xC0)
    // e depois deixa so o PIRQ ligado (padrao). Sem isso a BIOS pode roubar as teclas.
    uint32_t leg = pci_read32(bus, slot, func, 0xC0);
    pci_write32(bus, slot, func, 0xC0, (leg & 0xFFFF0000u) | 0x8F00);
    pci_enable_busmaster(bus, slot, func);
    UsbHcd *h = uhci_start((uint16_t)(bar4 & ~3u));
    pci_write32(bus, slot, func, 0xC0, (pci_read32(bus, slot, func, 0xC0) & 0xFFFF0000u) | 0x2000);
    (void)h;
}
