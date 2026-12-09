// ohci.c -- controlador USB OHCI (so root hub; hub externo fica pra depois)
//
// Funciona por polling: todas as interrupcoes do controlador ficam mascaradas e o
// usb_poll() olha as filas. Estruturas (HCCA, EDs, TDs) ficam num unico bloco DMA.
#include "usb.h"
#include "pci.h"
#include "idt.h"

// ---- registradores (offset em bytes) ----
#define R_REV        0x00
#define R_CONTROL    0x04
#define R_CMDSTATUS  0x08
#define R_INTRSTATUS 0x0C
#define R_INTRDISABLE 0x14
#define R_HCCA       0x18
#define R_CTRLHEAD   0x20
#define R_BULKHEAD   0x28
#define R_FMINTERVAL 0x34
#define R_PERIODSTART 0x40
#define R_RHDESCA    0x48
#define R_RHSTATUS   0x50
#define R_RHPORT     0x54

#define CTRL_PLE   0x04
#define CTRL_CLE   0x10
#define CTRL_OPER  0x80
#define CTRL_IR    0x100
#define CMD_HCR    0x01
#define CMD_CLF    0x02
#define CMD_OCR    0x08

// bits do RhPortStatus
#define PS_CCS   (1u << 0)
#define PS_PES   (1u << 1)
#define PS_PRS   (1u << 4)
#define PS_PPS   (1u << 8)
#define PS_LSDA  (1u << 9)
#define PS_CSC   (1u << 16)
#define PS_PRSC  (1u << 20)

// ---- estruturas DMA ----
typedef struct { uint32_t flags, tail, head, next; } __attribute__((aligned(16))) OEd;
typedef struct { uint32_t flags, cbp, next, be;     } __attribute__((aligned(16))) OTd;

#define ED_SKIP   (1u << 14)
#define TD_CC(f)  ((f) >> 28)

#define MAX_INT   6
#define INT_BUF   64
#define CTL_BUF   256

typedef struct {
    uint32_t hcca_int[32];
    uint16_t frame, pad;
    uint32_t done;
    uint8_t  rsvd[120];
} Hcca;

typedef struct {
    Hcca     hcca;                       // precisa de 256 de alinhamento (o bloco inteiro tem)
    OEd      ctl_ed;
    OEd      int_ed[MAX_INT];
    OTd      ctl_td[8];
    OTd      ctl_dummy;
    OTd      int_td[MAX_INT][2];
    uint8_t  ctl_buf[CTL_BUF];
    uint8_t  setup[8];
    uint8_t  int_buf[MAX_INT][INT_BUF];
} OhciDma;

typedef struct {
    volatile uint32_t *regs;
    OhciDma *dma;
    int      nports;
    uint8_t  port_dirty[16];             // porta com mudanca de conexao pendente
    uint8_t  port_busy[16];
    // endpoints de interrupcao ativas
    struct {
        UsbDev  *dev;
        UsbIntCb cb;
        void    *ctx;
        uint8_t  cur;                    // qual dos 2 TDs esta armado
        uint8_t  len;
    } ints[MAX_INT];
    UsbHcd hcd;
} Ohci;

static Ohci ohci_pool[2];
static int  ohci_n = 0;

#ifdef USB_HOST_TEST
// No teste no host quem responde pelos registradores e o simulador (ohci_sim.c)
extern uint32_t sim_rd(int off);
extern void     sim_wr(int off, uint32_t v);
static inline uint32_t rd(Ohci *o, int off)           { (void)o; return sim_rd(off); }
static inline void     wr(Ohci *o, int off, uint32_t v) { (void)o; sim_wr(off, v); }
#else
static inline uint32_t rd(Ohci *o, int off)           { return o->regs[off >> 2]; }
static inline void     wr(Ohci *o, int off, uint32_t v) { o->regs[off >> 2] = v; }
#endif
static inline uint32_t phys(const void *p)            { return (uint32_t)(uintptr_t)p; }
static inline void    *virt(uint32_t a)               { return (void *)(uintptr_t)a; }

// ----------------------------------------------------------------
// Transferencia de controle
// ----------------------------------------------------------------

static uint32_t td_flags(int dp, int toggle_bits, int rounding) {
    return (0xFu << 28) | (7u << 21) | ((uint32_t)dp << 19) | ((uint32_t)rounding << 18)
         | ((uint32_t)toggle_bits << 24);
}

static int ohci_control(UsbHcd *h, UsbDev *d, const uint8_t *setup, void *data, int len) {
    Ohci *o = h->priv;
    OhciDma *D = o->dma;
    if (len > CTL_BUF) return -1;
    int in = (setup[0] & 0x80) != 0;

    // Configura o ED de controle pro dispositivo (com skip ligado enquanto mexe)
    D->ctl_ed.flags |= ED_SKIP;
    timer_sleep(1);
    for (int i = 0; i < 8; i++) D->setup[i] = setup[i];
    if (!in) for (int i = 0; i < len; i++) D->ctl_buf[i] = ((uint8_t *)data)[i];

    int n = 0;
    OTd *t = D->ctl_td;
    // SETUP: DATA0
    t[n].flags = td_flags(0, 2, 0); t[n].cbp = phys(D->setup); t[n].be = phys(D->setup) + 7; n++;
    // DATA (se houver): comeca em DATA1
    int data_td = -1;
    if (len > 0) {
        data_td = n;
        t[n].flags = td_flags(in ? 2 : 1, 3, in ? 1 : 0);
        t[n].cbp = phys(D->ctl_buf); t[n].be = phys(D->ctl_buf) + len - 1; n++;
    }
    // STATUS: sentido oposto ao dos dados, sempre DATA1, sem dados
    t[n].flags = td_flags((len > 0 && in) ? 1 : 2, 3, 0); t[n].cbp = 0; t[n].be = 0; n++;
    for (int i = 0; i < n; i++) t[i].next = phys(i + 1 < n ? &t[i + 1] : &D->ctl_dummy);
    D->ctl_dummy.flags = D->ctl_dummy.cbp = D->ctl_dummy.next = D->ctl_dummy.be = 0;

    uint32_t mps = d->ep0_mps;
    D->ctl_ed.flags = (d->addr) | (0u << 7) | ((d->speed == USB_LOW ? 1u : 0u) << 13)
                    | (mps << 16) | ED_SKIP;
    D->ctl_ed.tail = phys(&D->ctl_dummy);
    D->ctl_ed.head = phys(&t[0]);
    D->ctl_ed.flags &= ~ED_SKIP;
    wr(o, R_CMDSTATUS, CMD_CLF);

    // Espera terminar (head alcanca o tail) ou o ED parar por erro (bit 0 do head)
    uint32_t t0 = timer_get_ticks();
    int done = 0, halted = 0;
    while (timer_get_ticks() - t0 < 500) {
        uint32_t hd = D->ctl_ed.head;
        if (hd & 1) { halted = 1; break; }
        if ((hd & ~0xFu) == D->ctl_ed.tail) { done = 1; break; }
        wr(o, R_CMDSTATUS, CMD_CLF);      // garante que o controlador olha a lista de novo
    }
    wr(o, R_INTRSTATUS, 0x2);             // limpa WDH (fila "done" que a gente nao usa)

    int ret = -1;
    if (done) {
        ret = 0;
        for (int i = 0; i < n; i++) if (TD_CC(t[i].flags) != 0) { ret = -1; break; }
        if (ret == 0 && data_td >= 0) {
            uint32_t cbp = t[data_td].cbp;
            int got = cbp ? (int)(cbp - phys(D->ctl_buf)) : len;
            if (got > len) got = len;
            if (in) for (int i = 0; i < got; i++) ((uint8_t *)data)[i] = D->ctl_buf[i];
            ret = got;
        }
    }
    if (!done) {
        // cancela: pula o ED e esvazia a fila
        D->ctl_ed.flags |= ED_SKIP;
        timer_sleep(2);
        D->ctl_ed.head = D->ctl_ed.tail;
        (void)halted;
    }
    D->ctl_ed.flags |= ED_SKIP;
    D->ctl_ed.head = D->ctl_ed.tail = phys(&D->ctl_dummy);
    return ret;
}

// ----------------------------------------------------------------
// Endpoints de interrupcao (teclado/mouse)
// ----------------------------------------------------------------

static void int_arm(Ohci *o, int j) {
    OhciDma *D = o->dma;
    OTd *x = &D->int_td[j][o->ints[j].cur];
    OTd *y = &D->int_td[j][o->ints[j].cur ^ 1];
    uint8_t *buf = D->int_buf[j];
    int len = o->ints[j].len;
    y->flags = y->cbp = y->next = y->be = 0;
    x->flags = td_flags(2, 0, 1);               // IN, toggle vem do ED, aceita pacote curto
    x->cbp   = phys(buf);
    x->be    = phys(buf) + len - 1;
    x->next  = phys(y);
    D->int_ed[j].tail = phys(y);                // publicar o tail por ultimo: arma o TD
}

static int ohci_int_start(UsbHcd *h, UsbDev *d, int ep, int mps, int interval,
                          UsbIntCb cb, void *ctx) {
    (void)interval;                              // todas as 32 posicoes apontam pra lista: 1 ms
    Ohci *o = h->priv;
    OhciDma *D = o->dma;
    int j;
    for (j = 0; j < MAX_INT; j++) if (!o->ints[j].dev) break;
    if (j == MAX_INT) return -1;
    if (mps > INT_BUF) mps = INT_BUF;
    if (mps < 1) return -1;

    o->ints[j].dev = d; o->ints[j].cb = cb; o->ints[j].ctx = ctx;
    o->ints[j].cur = 0; o->ints[j].len = (uint8_t)mps;

    OEd *ed = &D->int_ed[j];
    OTd *x = &D->int_td[j][0];
    x->flags = x->cbp = x->next = x->be = 0;
    ed->flags = d->addr | ((uint32_t)(ep & 15) << 7) | (2u << 11)       // D = IN
              | ((d->speed == USB_LOW ? 1u : 0u) << 13) | ((uint32_t)mps << 16) | ED_SKIP;
    ed->head = ed->tail = phys(x);                // toggle DATA0
    int_arm(o, j);
    ed->flags &= ~ED_SKIP;
    return 0;
}

static void ohci_dev_gone(UsbHcd *h, UsbDev *d) {
    Ohci *o = h->priv;
    for (int j = 0; j < MAX_INT; j++) {
        if (o->ints[j].dev == d) {
            o->dma->int_ed[j].flags |= ED_SKIP;
            o->ints[j].dev = 0;
        }
    }
}

static void int_service(Ohci *o) {
    OhciDma *D = o->dma;
    for (int j = 0; j < MAX_INT; j++) {
        if (!o->ints[j].dev) continue;
        OEd *ed = &D->int_ed[j];
        OTd *x = &D->int_td[j][o->ints[j].cur];
        uint32_t hd = ed->head;
        if ((hd & ~0xFu) == phys(x) && !(hd & 1)) continue;    // nada novo ainda (NAK)
        int cc = TD_CC(x->flags);
        int got = 0;
        if (cc == 0) {
            uint32_t cbp = x->cbp;
            got = cbp ? (int)(cbp - phys(D->int_buf[j])) : o->ints[j].len;
        }
        // reerguer: limpa halt (preserva o bit de toggle) e rearma o proximo TD
        if (hd & 1) ed->head = hd & ~1u;
        UsbIntCb cb = o->ints[j].cb; void *ctx = o->ints[j].ctx;
        uint8_t tmp[INT_BUF];
        for (int i = 0; i < got; i++) tmp[i] = D->int_buf[j][i];
        o->ints[j].cur ^= 1;
        int_arm(o, j);
        if (cc == 0 && cb) cb(ctx, tmp, got);
    }
    wr(o, R_INTRSTATUS, 0x2);
}

// ----------------------------------------------------------------
// Root hub
// ----------------------------------------------------------------

static void port_connect(Ohci *o, int p) {
    int off = R_RHPORT + 4 * p;
    timer_sleep(100);                              // debounce (USB pede 100 ms)
    wr(o, off, PS_PRS);                            // reset da porta
    uint32_t t0 = timer_get_ticks();
    while (!(rd(o, off) & PS_PRSC) && timer_get_ticks() - t0 < 200) timer_sleep(1);
    wr(o, off, PS_PRSC);                           // limpa o aviso
    timer_sleep(20);                               // tempo de recuperacao pos-reset
    uint32_t st = rd(o, off);
    if (!(st & PS_CCS)) return;
    if (!(st & PS_PES)) { wr(o, off, PS_PES); timer_sleep(5); st = rd(o, off); }
    if (!(st & PS_PES)) return;
    int speed = (st & PS_LSDA) ? USB_LOW : USB_FULL;
    usb_attach(&o->hcd, speed, p);
}

static void ohci_poll(UsbHcd *h) {
    Ohci *o = h->priv;
    for (int p = 0; p < o->nports; p++) {
        uint32_t st = rd(o, R_RHPORT + 4 * p);
        if (st & PS_CSC) {
            wr(o, R_RHPORT + 4 * p, PS_CSC);        // limpa o aviso (escrever 1 limpa)
            o->port_dirty[p] = 1;
        }
    }
    for (int p = 0; p < o->nports; p++) {
        if (!o->port_dirty[p]) continue;
        o->port_dirty[p] = 0;
        uint32_t st = rd(o, R_RHPORT + 4 * p);
        usb_detach(h, p);                            // se havia algo ali, sumiu (ou trocou)
        if (st & PS_CCS) port_connect(o, p);
    }
    int_service(o);
}

// ----------------------------------------------------------------
// Inicializacao
// ----------------------------------------------------------------

UsbHcd *ohci_start(volatile uint32_t *regs) {
    if (ohci_n >= 2) return 0;
    Ohci *o = &ohci_pool[ohci_n];
    o->regs = regs;
    if ((rd(o, R_REV) & 0xFF) != 0x10) return 0;
    o->dma = usb_dma_alloc(sizeof(OhciDma), 256);
    if (!o->dma) return 0;
    OhciDma *D = o->dma;

    // 1) Se a BIOS (SMM) ainda manda no controlador, pede a posse e espera
    if (rd(o, R_CONTROL) & CTRL_IR) {
        wr(o, R_CMDSTATUS, CMD_OCR);
        uint32_t t0 = timer_get_ticks();
        while ((rd(o, R_CONTROL) & CTRL_IR) && timer_get_ticks() - t0 < 500) timer_sleep(1);
    }

    // 2) Reset do controlador (tem 10 ms pra voltar)
    wr(o, R_INTRDISABLE, 0xC000007F);
    wr(o, R_CMDSTATUS, CMD_HCR);
    uint32_t t0 = timer_get_ticks();
    while ((rd(o, R_CMDSTATUS) & CMD_HCR) && timer_get_ticks() - t0 < 30) timer_sleep(1);
    if (rd(o, R_CMDSTATUS) & CMD_HCR) { usb_log("OHCI: reset do controlador nao terminou", 0); return 0; }

    // 3) Listas: ED de controle fica pulado ate ter transferencia; interrupt EDs encadeados
    D->ctl_ed.flags = ED_SKIP;
    D->ctl_ed.head = D->ctl_ed.tail = phys(&D->ctl_dummy);
    for (int j = 0; j < MAX_INT; j++) {
        D->int_ed[j].flags = ED_SKIP;
        D->int_ed[j].next  = (j + 1 < MAX_INT) ? phys(&D->int_ed[j + 1]) : 0;
    }
    for (int i = 0; i < 32; i++) D->hcca.hcca_int[i] = phys(&D->int_ed[0]);

    wr(o, R_HCCA, phys(&D->hcca));
    wr(o, R_CTRLHEAD, phys(&D->ctl_ed));
    wr(o, R_BULKHEAD, 0);

    uint32_t fm = rd(o, R_FMINTERVAL);
    uint32_t fi = fm & 0x3FFF;
    if (fi < 0x2000 || fi > 0x3000) fi = 11999;            // padrao do 1 ms
    wr(o, R_FMINTERVAL, fi | (((fi - 210) * 6 / 7) << 16) | ((fm & 0x80000000u) ^ 0x80000000u));
    wr(o, R_PERIODSTART, fi * 9 / 10);

    // 4) Operacional: lista periodica + controle (bulk e isocrono nao usamos)
    wr(o, R_CONTROL, CTRL_OPER | CTRL_PLE | CTRL_CLE);

    // 5) Liga a energia das portas e espera o tempo de "power good"
    uint32_t da = rd(o, R_RHDESCA);
    o->nports = da & 0xFF;
    if (o->nports > 15) o->nports = 15;
    wr(o, R_RHSTATUS, 1u << 16);                           // LPSC: liga todas as portas
    for (int p = 0; p < o->nports; p++) wr(o, R_RHPORT + 4 * p, PS_PPS);
    timer_sleep(((da >> 24) & 0xFF) * 2 + 2);

    o->hcd.name      = "OHCI";
    o->hcd.priv      = o;
    o->hcd.control   = ohci_control;
    o->hcd.int_start = ohci_int_start;
    o->hcd.dev_gone  = ohci_dev_gone;
    o->hcd.poll      = ohci_poll;
    ohci_n++;
    if (usb_hcd_register(&o->hcd) < 0) return 0;

    // 6) Enumera o que ja estava plugado
    for (int p = 0; p < o->nports; p++)
        if (rd(o, R_RHPORT + 4 * p) & PS_CCS) o->port_dirty[p] = 1;
    ohci_poll(&o->hcd);
    return &o->hcd;
}

void ohci_probe(uint8_t bus, uint8_t slot, uint8_t func) {
    uint32_t bar0 = pci_read32(bus, slot, func, 0x10);
    if (bar0 & 1) return;                                  // OHCI usa memoria, nao I/O
    pci_enable_busmaster(bus, slot, func);                 // I/O + memoria + bus master
    ohci_start((volatile uint32_t *)(uintptr_t)(bar0 & ~0xFu));
}
