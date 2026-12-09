// hub.c -- hubs USB (o do QEMU, os externos e o "rate-matching hub" interno dos chipsets Intel)
//
// O hub avisa mudancas nas portas por uma endpoint de interrupcao (um bit por porta).
// O callback so anota; quem mexe nas portas e o usb_hub_tick(), chamado do usb_poll(),
// porque ligar um dispositivo envolve varias transferencias de controle e esperas.
#include "usb.h"
#include "idt.h"

#define MAX_HUB 4

typedef struct {
    UsbDev  *dev;
    uint8_t  nports;
    volatile uint32_t pending;     // bit (n-1) = porta n precisa de atencao
    uint32_t failed;               // bit (n-1) = o dispositivo da porta n ja falhou: nao insiste
} Hub;

static Hub hubs[MAX_HUB];

// pedidos de classe do hub
#define H_GET_STATUS   0
#define H_CLEAR_FEAT   1
#define H_SET_FEAT     3
#define F_PORT_CONN    0
#define F_PORT_ENABLE  1
#define F_PORT_RESET   4
#define F_PORT_POWER   8
#define F_C_CONN       16
#define F_C_ENABLE     17
#define F_C_OVERCUR    19
#define F_C_RESET      20

static void hub_cb(void *ctx, const uint8_t *buf, int len) {
    Hub *h = ctx;
    uint32_t m = 0;
    for (int i = 0; i < len && i < 4; i++) m |= (uint32_t)buf[i] << (8 * i);
    h->pending |= (m >> 1);                      // bit 0 e o proprio hub: ignorado
}

static int port_status(Hub *h, int p, uint16_t *ps, uint16_t *pc) {
    uint8_t st[4];
    if (usb_control(h->dev, 0xA3, H_GET_STATUS, 0, (uint16_t)p, st, 4) < 4) return -1;
    *ps = (uint16_t)(st[0] | (st[1] << 8));
    *pc = (uint16_t)(st[2] | (st[3] << 8));
    return 0;
}

int usb_hub_attach(UsbDev *d, const uint8_t *cfg, int cfglen) {
    Hub *h = 0;
    for (int i = 0; i < MAX_HUB; i++) if (!hubs[i].dev) { h = &hubs[i]; break; }
    if (!h) return -1;

    // endpoint de interrupcao IN (avisos de mudanca de porta)
    int ep = -1, mps = 0, interval = 12;
    for (int i = 0; i + 7 <= cfglen && cfg[i] >= 2; i += cfg[i]) {
        if (cfg[i + 1] == 5 && cfg[i] >= 7 && (cfg[i + 2] & 0x80) && (cfg[i + 3] & 3) == 3) {
            ep = cfg[i + 2] & 0x0F; mps = cfg[i + 4] | (cfg[i + 5] << 8); interval = cfg[i + 6];
            break;
        }
    }
    if (ep < 0 || mps < 1) return -1;

    // descritor do hub: [2] numero de portas, [5] tempo de energia ate "power good" (x2 ms)
    uint8_t hd[16];
    int n = usb_control(d, 0xA0, 6, 0x2900, 0, hd, 9);
    if (n < 7 || hd[2] < 1) { usb_log("hub: descritor do hub invalido/falhou", n); return -1; }
    int nports = hd[2] > 15 ? 15 : hd[2];

    h->dev = d; h->nports = (uint8_t)nports; h->pending = 0; h->failed = 0;
    for (int p = 1; p <= nports; p++)
        usb_control(d, 0x23, H_SET_FEAT, F_PORT_POWER, (uint16_t)p, 0, 0);
    timer_sleep(hd[5] * 2 + 20);

    if (d->hcd->int_start(d->hcd, d, ep, mps, interval, hub_cb, h) != 0) { usb_log("hub: nao deu pra monitorar as portas", 0); h->dev = 0; return -1; }
    h->pending = (nports >= 32) ? 0xFFFFFFFFu : ((1u << nports) - 1);   // olha todas as portas uma vez
    return 0;
}

void usb_hub_detach(UsbDev *d) {
    for (int i = 0; i < MAX_HUB; i++) if (hubs[i].dev == d) hubs[i].dev = 0;
}

static void port_service(Hub *h, int p) {
    uint16_t ps, pc;
    if (port_status(h, p, &ps, &pc) < 0) return;

    // limpa os bits de mudanca (senao o hub continua avisando)
    if (pc & 0x01) usb_control(h->dev, 0x23, H_CLEAR_FEAT, F_C_CONN,   (uint16_t)p, 0, 0);
    if (pc & 0x02) usb_control(h->dev, 0x23, H_CLEAR_FEAT, F_C_ENABLE, (uint16_t)p, 0, 0);
    if (pc & 0x08) usb_control(h->dev, 0x23, H_CLEAR_FEAT, F_C_OVERCUR,(uint16_t)p, 0, 0);
    if (pc & 0x10) usb_control(h->dev, 0x23, H_CLEAR_FEAT, F_C_RESET,  (uint16_t)p, 0, 0);

    uint32_t bit = 1u << (p - 1);
    if (pc & 0x01) h->failed &= ~bit;                          // conexao mudou: vale tentar de novo
    int has = usb_has_child(h->dev, p);
    if ((pc & 0x01) && has) { usb_detach_child(h->dev, p); has = 0; }   // trocou ou saiu
    if (!(ps & 0x01)) { h->failed &= ~bit; if (has) usb_detach_child(h->dev, p); return; }
    if (has) return;
    if (h->failed & bit) return;       // ja tentamos e nao deu (sem driver, por ex.): nao fica em loop

    // Dispositivo novo: debounce, reset da porta, espera acabar
    timer_sleep(100);
    usb_control(h->dev, 0x23, H_SET_FEAT, F_PORT_RESET, (uint16_t)p, 0, 0);
    uint32_t t0 = timer_get_ticks();
    for (;;) {
        timer_sleep(5);
        if (port_status(h, p, &ps, &pc) < 0) return;
        if (pc & 0x10) break;                                  // C_PORT_RESET: terminou
        if (timer_get_ticks() - t0 > 500) { usb_log("hub: reset da porta nao terminou, porta", p); return; }
    }
    usb_control(h->dev, 0x23, H_CLEAR_FEAT, F_C_RESET, (uint16_t)p, 0, 0);
    timer_sleep(20);                                           // recuperacao pos-reset
    if (port_status(h, p, &ps, &pc) < 0) return;
    if (!(ps & 0x01) || !(ps & 0x02)) { usb_log("hub: porta nao habilitou apos o reset, status", ps); return; }
    int speed = (ps & 0x0200) ? USB_LOW : (ps & 0x0400) ? USB_HIGH : USB_FULL;
    if (usb_attach_child(h->dev, p, speed) != 0) h->failed |= bit;
}

void usb_hub_tick(void) {
    for (int i = 0; i < MAX_HUB; i++) {
        Hub *h = &hubs[i];
        if (!h->dev || !h->pending) continue;
        for (int p = 1; p <= h->nports; p++) {
            if (!h->dev) break;                       // hub removido no meio do atendimento
            if (h->pending & (1u << (p - 1))) {
                h->pending &= ~(1u << (p - 1));
                port_service(h, p);
            }
        }
    }
}

int usb_hub_is(UsbDev *d) {
    for (int i = 0; i < MAX_HUB; i++) if (hubs[i].dev == d) return 1;
    return 0;
}
