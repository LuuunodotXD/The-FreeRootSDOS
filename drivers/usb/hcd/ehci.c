// ehci.c -- controlador USB 2.0 (EHCI). Obrigatorio em PCs com chipset Intel serie 5 em diante
// (ex.: H61): la nao ha UHCI/OHCI, os dispositivos ficam atras de um hub interno de alta
// velocidade ("rate-matching hub"). Dispositivos full/low speed atras de um hub de alta
// velocidade falam por transacoes "split": a QH leva o endereco do hub e o numero da porta
// (campos HubAddr/Port), e o controlador cuida de dividir cada transferencia em
// start-split / complete-split.
//
// Por polling, como os outros. Duas listas:
//   assincrona (controle): QH "cabeca" circular; o QH de controle e ligado so durante cada
//                          transferencia e desligado com a campainha (IAAD) depois.
//   periodica (teclado/mouse/hub): lista de 1024 frames; a cada 8 ms aponta pra uma cadeia
//                          fixa de QHs de interrupcao (os nao usados ficam com SMask = 0).
#include "usb.h"
#include "pci.h"
#include "idt.h"

// ---- registradores de operacao (offset a partir de CAPLENGTH) ----
#define E_CMD      0x00
#define E_STS      0x04
#define E_INTR     0x08
#define E_FRINDEX  0x0C
#define E_SEGMENT  0x10
#define E_PERIODIC 0x14
#define E_ASYNC    0x18
#define E_CFGFLAG  0x40
#define E_PORT     0x44

#define CMD_RS     (1u << 0)
#define CMD_HCRESET (1u << 1)
#define CMD_PSE    (1u << 4)
#define CMD_ASE    (1u << 5)
#define CMD_IAAD   (1u << 6)
#define CMD_ITC1   (1u << 16)
#define STS_IAA    (1u << 5)
#define STS_HALT   (1u << 12)

#define PORT_CCS   (1u << 0)
#define PORT_CSC   (1u << 1)
#define PORT_PE    (1u << 2)
#define PORT_PEC   (1u << 3)
#define PORT_OCC   (1u << 5)
#define PORT_RESET (1u << 8)
#define PORT_PP    (1u << 12)
#define PORT_OWNER (1u << 13)
#define PORT_W1C   (PORT_CSC | PORT_PEC | PORT_OCC)

// ---- estruturas DMA ----
#define LP_T   1u
#define LP_QH  2u            // tipo "QH" nos bits 2:1 do ponteiro

#define TK_ACTIVE  0x80u
#define TK_HALTED  0x40u
#define TK_ERRS    0x78u     // buffer, babble, transacao, microframe perdido
#define PID_OUT    0u
#define PID_IN     1u
#define PID_SETUP  2u

// qTD / overlay: 3 dwords de controle + 5 ponteiros de buffer + 5 extensoes de 64 bits
typedef struct { uint32_t next, alt, token, buf[5], ext[5]; } QtdRaw;
typedef struct { QtdRaw q; uint32_t pad[3]; } __attribute__((aligned(32))) Qtd;                   // 64
typedef struct { uint32_t horiz, chars, caps, cur; QtdRaw ov; uint32_t pad[7]; } __attribute__((aligned(32))) Qh;  // 96

#define MAX_INT   6
#define INT_BUF   64
#define CTL_BUF   256

typedef struct {
    Qh      head;                 // cabeca da lista assincrona (H = 1, parada)
    Qh      ctl_qh;
    Qh      int_qh[MAX_INT];
    Qtd     ctl_qtd[3];           // SETUP, DATA, STATUS
    Qtd     int_qtd[MAX_INT];
    uint8_t ctl_buf[CTL_BUF];
    uint8_t setup[8];
    uint8_t int_buf[MAX_INT][INT_BUF];
} EhciDma;

typedef struct {
    volatile uint8_t *base;
    uint32_t caplen;
    EhciDma  *dma;
    uint32_t *frames;
    int      nports;
    uint8_t  port_dirty[16];
    struct {
        UsbDev  *dev;
        UsbIntCb cb;
        void    *ctx;
        uint8_t  tog, len;
    } ints[MAX_INT];
    UsbHcd hcd;
} Ehci;

static Ehci ehci_pool[2];
static int  ehci_n = 0;

#ifdef USB_HOST_TEST
extern uint32_t ehci_rd(int off);               // offset absoluto a partir da base
extern void     ehci_wr(int off, uint32_t v);
static inline uint32_t rd(Ehci *e, int off)           { return ehci_rd((int)e->caplen + off); }
static inline void     wr(Ehci *e, int off, uint32_t v) { ehci_wr((int)e->caplen + off, v); }
#else
static inline uint32_t rd(Ehci *e, int off)           { return *(volatile uint32_t *)(e->base + e->caplen + off); }
static inline void     wr(Ehci *e, int off, uint32_t v) { *(volatile uint32_t *)(e->base + e->caplen + off) = v; }
#endif

static inline uint32_t phys(const void *p) { return (uint32_t)(uintptr_t)p; }

// ----------------------------------------------------------------
// Ajudantes
// ----------------------------------------------------------------

// Hub de alta velocidade mais proximo (o "transaction translator") e a porta dele por onde
// passa o caminho ate o dispositivo. Devolve 0 se o dispositivo ja e de alta velocidade.
static int tt_info(UsbDev *d, int *hubaddr, int *port) {
    if (d->speed == USB_HIGH) return 0;
    UsbDev *c = d;
    while (c->parent && c->parent->speed != USB_HIGH) c = c->parent;
    if (!c->parent) return 0;                   // full/low direto na raiz: nao acontece aqui
    *hubaddr = c->parent->addr;
    *port = c->port;
    return 1;
}

static int eps_of(UsbDev *d) { return d->speed == USB_HIGH ? 2 : d->speed == USB_LOW ? 1 : 0; }

static void qtd_buf(Qtd *q, const void *p) {
    uint32_t a = phys(p);
    q->q.buf[0] = a;
    for (int i = 1; i < 5; i++) q->q.buf[i] = (a & ~0xFFFu) + 0x1000u * (uint32_t)i;
    for (int i = 0; i < 5; i++) q->q.ext[i] = 0;
}

static void qtd_fill(Qtd *q, int pid, int len, int tog, const void *buf, uint32_t next, uint32_t alt, int ioc) {
    q->q.next = next;
    q->q.alt  = alt;
    if (buf) qtd_buf(q, buf); else for (int i = 0; i < 5; i++) { q->q.buf[i] = 0; q->q.ext[i] = 0; }
    q->q.token = TK_ACTIVE | ((uint32_t)pid << 8) | (3u << 10) | (ioc ? (1u << 15) : 0)
               | ((uint32_t)len << 16) | ((uint32_t)tog << 31);
}

static void qh_idle(Qh *q) {                    // QH que o controlador enxerga mas nao executa
    q->chars = 0; q->caps = 0; q->cur = 0;
    q->ov.next = LP_T; q->ov.alt = LP_T; q->ov.token = TK_HALTED;
}

// ----------------------------------------------------------------
// Transferencia de controle
// ----------------------------------------------------------------

static void async_doorbell(Ehci *e) {
    wr(e, E_CMD, rd(e, E_CMD) | CMD_IAAD);
    uint32_t t0 = timer_get_ticks();
    while (!(rd(e, E_STS) & STS_IAA) && timer_get_ticks() - t0 < 100) timer_sleep(1);
    wr(e, E_STS, STS_IAA);
}

static int ehci_control(UsbHcd *h, UsbDev *d, const uint8_t *setup, void *data, int len) {
    Ehci *e = h->priv;
    EhciDma *D = e->dma;
    if (len > CTL_BUF) return -1;
    int in = (setup[0] & 0x80) != 0;

    for (int i = 0; i < 8; i++) D->setup[i] = setup[i];
    if (!in) for (int i = 0; i < len; i++) D->ctl_buf[i] = ((uint8_t *)data)[i];

    Qtd *qs = &D->ctl_qtd[0], *qd = &D->ctl_qtd[1], *qt = &D->ctl_qtd[2];
    qtd_fill(qt, (len > 0 && in) ? PID_OUT : PID_IN, 0, 1, 0, LP_T, LP_T, 1);          // STATUS
    if (len > 0) {
        qtd_fill(qd, in ? PID_IN : PID_OUT, len, 1, D->ctl_buf, phys(qt), phys(qt), 0); // DATA (curto -> STATUS)
        qtd_fill(qs, PID_SETUP, 8, 0, D->setup, phys(qd), LP_T, 0);
    } else {
        qtd_fill(qs, PID_SETUP, 8, 0, D->setup, phys(qt), LP_T, 0);
    }

    // Configura o QH com ele desligado da lista
    int hubaddr = 0, hubport = 0;
    int split = tt_info(d, &hubaddr, &hubport);
    Qh *q = &D->ctl_qh;
    q->chars = (uint32_t)d->addr | ((uint32_t)eps_of(d) << 12) | (1u << 14)               // DTC: toggle vem do qTD
             | ((uint32_t)d->ep0_mps << 16) | (split ? (1u << 27) : 0);                   // C: controle nao-HS
    q->caps  = (1u << 30) | (split ? ((uint32_t)hubaddr << 16) | ((uint32_t)hubport << 23) : 0);
    q->cur = 0;
    q->ov.next = phys(qs); q->ov.alt = LP_T; q->ov.token = 0;
    for (int i = 0; i < 5; i++) { q->ov.buf[i] = 0; q->ov.ext[i] = 0; }

    // Liga na lista (depois da cabeca) e espera
    q->horiz = D->head.horiz;
    D->head.horiz = phys(q) | LP_QH;

    uint32_t t0 = timer_get_ticks();
    int done = 0, err = 0;
    while (timer_get_ticks() - t0 < 500) {
        if (!(qt->q.token & TK_ACTIVE)) { done = 1; break; }
        if ((qs->q.token | qd->q.token | qt->q.token) & (TK_HALTED | TK_ERRS)) { err = 1; break; }
    }

    // Desliga e espera o controlador largar o QH (campainha), senao nao da pra mexer nele
    D->head.horiz = phys(&D->head) | LP_QH;
    async_doorbell(e);

    int ret = -1;
    if (done && !err && !((qs->q.token | qd->q.token | qt->q.token) & (TK_HALTED | TK_ERRS))) {
        ret = 0;
        if (len > 0) {
            int left = (int)((qd->q.token >> 16) & 0x7FFF);
            ret = len - left;
            if (in) for (int i = 0; i < ret; i++) ((uint8_t *)data)[i] = D->ctl_buf[i];
        }
    }
    return ret;
}

// ----------------------------------------------------------------
// Endpoints de interrupcao (periodica)
// ----------------------------------------------------------------

static void int_arm(Ehci *e, int j) {
    EhciDma *D = e->dma;
    Qtd *q = &D->int_qtd[j];
    qtd_fill(q, PID_IN, e->ints[j].len, e->ints[j].tog, D->int_buf[j], LP_T, LP_T, 0);
    Qh *qh = &D->int_qh[j];
    qh->ov.alt = LP_T;
    qh->ov.token = 0;
    qh->ov.next = phys(q);
}

static int ehci_int_start(UsbHcd *h, UsbDev *d, int ep, int mps, int interval,
                          UsbIntCb cb, void *ctx) {
    (void)interval;                                   // sempre a cada 8 ms
    Ehci *e = h->priv;
    EhciDma *D = e->dma;
    int j;
    for (j = 0; j < MAX_INT; j++) if (!e->ints[j].dev) break;
    if (j == MAX_INT) return -1;
    if (mps > INT_BUF) mps = INT_BUF;
    if (mps < 1) return -1;

    e->ints[j].dev = d; e->ints[j].cb = cb; e->ints[j].ctx = ctx;
    e->ints[j].tog = 0; e->ints[j].len = (uint8_t)mps;

    int hubaddr = 0, hubport = 0;
    int split = tt_info(d, &hubaddr, &hubport);
    Qh *qh = &D->int_qh[j];
    qh->chars = (uint32_t)d->addr | ((uint32_t)(ep & 15) << 8) | ((uint32_t)eps_of(d) << 12)
              | (1u << 14) | ((uint32_t)mps << 16);
    int_arm(e, j);
    // So por ultimo ligamos o SMask: e ele que faz o controlador executar o QH
    uint32_t smask = 0x01;                             // start-split no microframe 0
    uint32_t cmask = split ? 0x1C : 0;                 // complete-splits nos microframes 2, 3 e 4
    qh->caps = smask | (cmask << 8) | (split ? ((uint32_t)hubaddr << 16) | ((uint32_t)hubport << 23) : 0)
             | (1u << 30);
    return 0;
}

static void ehci_dev_gone(UsbHcd *h, UsbDev *d) {
    Ehci *e = h->priv;
    int any = 0;
    for (int j = 0; j < MAX_INT; j++) {
        if (e->ints[j].dev == d) {
            qh_idle(&e->dma->int_qh[j]);
            e->ints[j].dev = 0;
            any = 1;
        }
    }
    if (any) timer_sleep(2);                          // a lista periodica pode estar em cache ~1 frame
}

static void int_service(Ehci *e) {
    EhciDma *D = e->dma;
    for (int j = 0; j < MAX_INT; j++) {
        if (!e->ints[j].dev) continue;
        Qtd *q = &D->int_qtd[j];
        uint32_t tk = q->q.token;
        if (tk & TK_ACTIVE) {
            // Pode ter parado por erro: o QH fica com o overlay "halted" e o qTD ainda ativo
            if (!(D->int_qh[j].ov.token & TK_HALTED)) continue;
            int_arm(e, j);
            continue;
        }
        int got = -1;
        if (!(tk & (TK_HALTED | TK_ERRS))) {
            got = e->ints[j].len - (int)((tk >> 16) & 0x7FFF);
            if (got < 0) got = 0;
        }
        uint8_t tmp[INT_BUF];
        for (int i = 0; i < got && i < INT_BUF; i++) tmp[i] = D->int_buf[j][i];
        UsbIntCb cb = e->ints[j].cb; void *ctx = e->ints[j].ctx;
        if (got >= 0) e->ints[j].tog ^= 1;
        int_arm(e, j);
        if (got >= 0 && cb) cb(ctx, tmp, got);
    }
}

// ----------------------------------------------------------------
// Portas
// ----------------------------------------------------------------

static void port_connect(Ehci *e, int p) {
    int off = E_PORT + 4 * p;
    uint32_t st = rd(e, off);
    // Low-speed (linha em estado K) nunca e de alta velocidade: nao adianta resetar
    if (((st >> 10) & 3) == 1 && !(st & PORT_PE)) { wr(e, off, (st & ~PORT_W1C) | PORT_OWNER); return; }
    timer_sleep(100);                                  // debounce
    st = rd(e, off);
    if (!(st & PORT_CCS)) return;
    wr(e, off, (st & ~(PORT_W1C | PORT_PE)) | PORT_RESET);
    timer_sleep(50);
    st = rd(e, off);
    wr(e, off, st & ~(PORT_W1C | PORT_RESET));
    uint32_t t0 = timer_get_ticks();
    while ((rd(e, off) & PORT_RESET) && timer_get_ticks() - t0 < 20) timer_sleep(1);
    timer_sleep(10);                                   // recuperacao pos-reset
    st = rd(e, off);
    if (!(st & PORT_CCS)) return;
    if (!(st & PORT_PE)) {                             // nao e de alta velocidade: entrega ao companheiro
        usb_log("EHCI: porta sem alta velocidade, entregue ao companheiro, porta", p);
        wr(e, off, (st & ~PORT_W1C) | PORT_OWNER);
        return;
    }
    wr(e, off, st | PORT_W1C);                         // limpa os avisos de mudanca
    usb_attach(&e->hcd, USB_HIGH, p);
}

static void ehci_poll(UsbHcd *h) {
    Ehci *e = h->priv;
    for (int p = 0; p < e->nports; p++) {
        uint32_t st = rd(e, E_PORT + 4 * p);
        if (st & PORT_CSC) {
            wr(e, E_PORT + 4 * p, (st & ~(PORT_PEC | PORT_OCC)) | PORT_CSC);   // escrever 1 limpa
            e->port_dirty[p] = 1;
        }
    }
    for (int p = 0; p < e->nports; p++) {
        if (!e->port_dirty[p]) continue;
        e->port_dirty[p] = 0;
        usb_detach(h, p);
        uint32_t st = rd(e, E_PORT + 4 * p);
        if ((st & PORT_CCS) && !(st & PORT_OWNER)) port_connect(e, p);
    }
    int_service(e);
}

// ----------------------------------------------------------------
// Inicializacao
// ----------------------------------------------------------------

UsbHcd *ehci_start(volatile uint8_t *base) {
    if (ehci_n >= 2) return 0;
    Ehci *e = &ehci_pool[ehci_n];
    e->base = base;
#ifdef USB_HOST_TEST
    e->caplen = ehci_rd(0) & 0xFF;
    uint32_t hcs = ehci_rd(4);
#else
    e->caplen = *(volatile uint8_t *)base;
    uint32_t hcs = *(volatile uint32_t *)(base + 4);
#endif
    e->nports = (int)(hcs & 0xF);
    if (e->nports < 1) return 0;
    if (e->nports > 15) e->nports = 15;

    e->dma = usb_dma_alloc(sizeof(EhciDma), 32);
    e->frames = usb_dma_alloc(4096, 4096);
    if (!e->dma || !e->frames) return 0;
    EhciDma *D = e->dma;

    // Para o controlador e faz o reset
    wr(e, E_CMD, rd(e, E_CMD) & ~CMD_RS);
    uint32_t t0 = timer_get_ticks();
    while (!(rd(e, E_STS) & STS_HALT) && timer_get_ticks() - t0 < 100) timer_sleep(1);
    wr(e, E_CMD, CMD_HCRESET);
    t0 = timer_get_ticks();
    while ((rd(e, E_CMD) & CMD_HCRESET) && timer_get_ticks() - t0 < 250) timer_sleep(1);
    if (rd(e, E_CMD) & CMD_HCRESET) { usb_log("EHCI: reset do controlador nao terminou", 0); return 0; }
    wr(e, E_INTR, 0);                                  // sem interrupcoes: so polling
    wr(e, E_STS, 0x3F);
    wr(e, E_SEGMENT, 0);

    // Lista assincrona: so a cabeca, circular e parada
    qh_idle(&D->head);
    D->head.chars = (1u << 15);                        // H: cabeca da lista de reclamacao
    D->head.horiz = phys(&D->head) | LP_QH;
    qh_idle(&D->ctl_qh);

    // Lista periodica: a cada 8 frames entra na cadeia de QHs de interrupcao
    for (int j = 0; j < MAX_INT; j++) {
        qh_idle(&D->int_qh[j]);
        D->int_qh[j].horiz = (j + 1 < MAX_INT) ? (phys(&D->int_qh[j + 1]) | LP_QH) : LP_T;
    }
    for (int i = 0; i < 1024; i++)
        e->frames[i] = (i % 8 == 0) ? (phys(&D->int_qh[0]) | LP_QH) : LP_T;

    wr(e, E_PERIODIC, phys(e->frames));
    wr(e, E_ASYNC, phys(&D->head));
    wr(e, E_CMD, CMD_ITC1 | CMD_ASE | CMD_PSE | CMD_RS);
    wr(e, E_CFGFLAG, 1);                               // todas as portas ficam com o EHCI
    t0 = timer_get_ticks();
    while ((rd(e, E_STS) & STS_HALT) && timer_get_ticks() - t0 < 100) timer_sleep(1);
    timer_sleep(5);

    // Energia nas portas (se o controlador controla) e tempo pra detectar conexoes
    for (int p = 0; p < e->nports; p++) {
        uint32_t st = rd(e, E_PORT + 4 * p);
        wr(e, E_PORT + 4 * p, (st & ~PORT_W1C) | PORT_PP);
    }
    timer_sleep(30);

    e->hcd.name      = "EHCI";
    e->hcd.priv      = e;
    e->hcd.control   = ehci_control;
    e->hcd.int_start = ehci_int_start;
    e->hcd.dev_gone  = ehci_dev_gone;
    e->hcd.poll      = ehci_poll;
    ehci_n++;
    if (usb_hcd_register(&e->hcd) < 0) return 0;

    for (int p = 0; p < e->nports; p++) {
        uint32_t st = rd(e, E_PORT + 4 * p);
        if ((st & PORT_CCS) && !(st & PORT_OWNER)) e->port_dirty[p] = 1;
    }
    ehci_poll(&e->hcd);
    return &e->hcd;
}

void ehci_probe(uint8_t bus, uint8_t slot, uint8_t func) {
    uint32_t bar0 = pci_read32(bus, slot, func, 0x10);
    if (bar0 & 1) return;                              // EHCI usa memoria
    pci_enable_busmaster(bus, slot, func);
    volatile uint8_t *base = (volatile uint8_t *)(uintptr_t)(bar0 & ~0xFu);

    // Tira o controle da BIOS ("USB legacy support"): capacidade 1 na lista estendida.
    // Sem isso a BIOS segue emulando teclado/mouse por SMI e disputa o controlador com a gente.
    uint32_t hcc = *(volatile uint32_t *)(base + 8);
    uint32_t eecp = (hcc >> 8) & 0xFF;
    for (int guard = 0; eecp >= 0x40 && guard < 16; guard++) {
        uint32_t cap = pci_read32(bus, slot, func, (uint8_t)eecp);
        if ((cap & 0xFF) == 1) {
            pci_write32(bus, slot, func, (uint8_t)eecp, cap | (1u << 24));        // "o SO assume"
            uint32_t t0 = timer_get_ticks();
            while ((pci_read32(bus, slot, func, (uint8_t)eecp) & (1u << 16)) && timer_get_ticks() - t0 < 1000)
                timer_sleep(10);
            if (pci_read32(bus, slot, func, (uint8_t)eecp) & (1u << 16)) usb_log("EHCI: a BIOS nao largou o controlador", 0);
            pci_write32(bus, slot, func, (uint8_t)eecp + 4, 0);                    // sem SMI de USB
            break;
        }
        eecp = (cap >> 8) & 0xFF;
    }
    ehci_start(base);
}
