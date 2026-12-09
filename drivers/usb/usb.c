// usb.c -- nucleo USB: registro de controladores e enumeracao de dispositivos
#include "usb.h"
#include "pci.h"
#include "idt.h"

#define MAX_HCD  8
#define MAX_DEV  16

static UsbHcd *hcds[MAX_HCD];
static int     nhcd = 0;
static UsbDev  devs[MAX_DEV];

// ----------------------------------------------------------------
// Memoria DMA: um bolsao fixo no .bss, alinhado em 4 KiB. O kernel e plano (sem paginacao),
// entao endereco virtual == fisico e qualquer coisa aqui esta abaixo de 4 GiB.
// ----------------------------------------------------------------
#ifndef USB_HOST_TEST
static uint8_t  arena[65536] __attribute__((aligned(4096)));
static uint32_t arena_used = 0;

void *usb_dma_alloc(uint32_t size, uint32_t align) {
    uint32_t off = (arena_used + align - 1) & ~(align - 1);
    if (off + size > sizeof(arena)) return 0;
    arena_used = off + size;
    for (uint32_t i = 0; i < size; i++) arena[off + i] = 0;
    return &arena[off];
}
#endif

// ----------------------------------------------------------------
// Diagnostico
// ----------------------------------------------------------------
#define LOG_MAX 12
static struct { const char *msg; int val; } logbuf[LOG_MAX];
static int log_n = 0;       // total ja anotado (o buffer e circular)

void usb_log(const char *msg, int val) {
    logbuf[log_n % LOG_MAX].msg = msg;
    logbuf[log_n % LOG_MAX].val = val;
    log_n++;
}
int usb_log_count(void) { return log_n < LOG_MAX ? log_n : LOG_MAX; }
const char *usb_log_get(int i, int *val) {            // 0 = o mais antigo ainda guardado
    int first = log_n < LOG_MAX ? 0 : log_n - LOG_MAX;
    int k = (first + i) % LOG_MAX;
    *val = logbuf[k].val;
    return logbuf[k].msg;
}

#define MAX_SEEN 16
static struct { uint8_t bus, slot, func, pi; int started; } seen[MAX_SEEN];
static int nseen = 0;
int usb_seen_count(void) { return nseen; }
int usb_seen_info(int i, uint8_t *bus, uint8_t *slot, uint8_t *func, uint8_t *pi, int *started) {
    if (i < 0 || i >= nseen) return 0;
    *bus = seen[i].bus; *slot = seen[i].slot; *func = seen[i].func; *pi = seen[i].pi;
    *started = seen[i].started;
    return 1;
}

int usb_hcd_register(UsbHcd *h) {
    if (nhcd >= MAX_HCD) return -1;
    hcds[nhcd++] = h;
    return 0;
}

int usb_hcd_count(void) { return nhcd; }

int usb_dev_info(int index, UsbDevInfo *o) {
    int n = 0;
    for (int i = 0; i < MAX_DEV; i++) {
        if (!devs[i].used) continue;
        if (n++ != index) continue;
        UsbDev *d = &devs[i];
        int proto = 0; uint32_t pk = 0;
        usb_hid_info(d, &proto, &pk);
        o->hcd = d->hcd->name; o->addr = d->addr; o->speed = d->speed; o->port = d->port;
        o->parent_addr = d->parent ? d->parent->addr : 0;
        o->is_hub = (uint8_t)usb_hub_is(d);
        o->kind = (uint8_t)proto; o->pkts = pk;
        return 1;
    }
    return 0;
}

int usb_dev_count(void) {
    int n = 0;
    for (int i = 0; i < MAX_DEV; i++) if (devs[i].used) n++;
    return n;
}

// ----------------------------------------------------------------
// Transferencias de controle
// ----------------------------------------------------------------

int usb_control(UsbDev *d, uint8_t rt, uint8_t rq, uint16_t val, uint16_t idx,
                void *data, uint16_t len) {
    uint8_t setup[8] = { rt, rq, (uint8_t)val, (uint8_t)(val >> 8),
                         (uint8_t)idx, (uint8_t)(idx >> 8),
                         (uint8_t)len, (uint8_t)(len >> 8) };
    return d->hcd->control(d->hcd, d, setup, data, len);
}

// ----------------------------------------------------------------
// Enumeracao
// ----------------------------------------------------------------

static UsbDev *dev_alloc(void) {
    for (int i = 0; i < MAX_DEV; i++) {
        if (!devs[i].used) {
            devs[i].used = 1;
            devs[i].addr = 0;
            devs[i].parent = 0;
            return &devs[i];
        }
    }
    return 0;
}

// Percorre o descritor de configuracao procurando interfaces HID de boot (teclado/mouse)
// e liga o driver HID em cada uma que achar. Devolve quantas ligou.
static int parse_config(UsbDev *d, const uint8_t *c, int total) {
    int found = 0;
    int iface = -1, proto = 0, is_boot = 0, got_ep = 0;
    int i = 0;
    while (i + 2 <= total) {
        int len = c[i], type = c[i + 1];
        if (len < 2 || i + len > total) break;
        if (type == 4 && len >= 9) {            // descritor de interface
            iface   = c[i + 2];
            // classe 3 = HID, subclasse 1 = boot, protocolo 1 = teclado / 2 = mouse
            is_boot = (c[i + 5] == 3 && c[i + 6] == 1 && (c[i + 7] == 1 || c[i + 7] == 2));
            proto   = c[i + 7];
            got_ep  = 0;
        } else if (type == 5 && len >= 7 && is_boot && !got_ep) {   // endpoint
            int addr = c[i + 2], attr = c[i + 3];
            int mps  = c[i + 4] | (c[i + 5] << 8);
            if ((addr & 0x80) && (attr & 3) == 3) {        // interrupt IN
                got_ep = 1;
                if (usb_hid_attach(d, iface, proto, addr & 0x0F, mps & 0x7FF, c[i + 6]) == 0)
                    found++;
            }
        }
        i += len;
    }
    return found;
}

static void dev_remove(UsbDev *d);

static int attach(UsbHcd *h, UsbDev *parent, int speed, int port) {
    UsbDev *d = dev_alloc();
    if (!d) return -1;
    d->hcd = h; d->speed = (uint8_t)speed; d->port = (uint8_t)port; d->parent = parent;
    d->ep0_mps = (speed == USB_HIGH) ? 64 : 8;   // alta velocidade e sempre 64; senao 8 ate ler o descritor

    uint8_t buf[256];
    int step = 1;

    // 1) primeiros 8 bytes do descritor de dispositivo (endereco 0) para saber o MPS da EP0
    if (usb_control(d, 0x80, 6, 0x0100, 0, buf, 8) < 8) goto fail;
    int mps = buf[7];
    if (mps != 8 && mps != 16 && mps != 32 && mps != 64) goto fail;
    d->ep0_mps = (uint8_t)mps;

    step = 2;
    // 2) endereco novo (1..N, igual ao indice na tabela + 1)
    uint8_t addr = (uint8_t)((d - devs) + 1);
    if (usb_control(d, 0x00, 5, addr, 0, 0, 0) < 0) goto fail;
    timer_sleep(10);                   // o dispositivo tem ate 2 ms pra assumir o endereco
    d->addr = addr;

    step = 3;
    // 3) descritor de dispositivo completo (classe 9 = hub)
    if (usb_control(d, 0x80, 6, 0x0100, 0, buf, 18) < 18) goto fail;
    int is_hub = (buf[4] == 9);

    step = 4;
    // 4) configuracao 1: le o cabecalho, depois o conjunto inteiro
    if (usb_control(d, 0x80, 6, 0x0200, 0, buf, 9) < 9) goto fail;
    int total = buf[2] | (buf[3] << 8);
    if (total < 9) goto fail;
    if (total > (int)sizeof(buf)) total = sizeof(buf);
    int got = usb_control(d, 0x80, 6, 0x0200, 0, buf, (uint16_t)total);
    if (got < 9) goto fail;
    uint8_t cfg_value = buf[5];

    step = 5;
    // 5) ativa a configuracao ANTES de ligar os drivers (eles ja falam com o dispositivo)
    if (usb_control(d, 0x00, 9, cfg_value, 0, 0, 0) < 0) goto fail;
    if (is_hub) {
        if (usb_hub_attach(d, buf, got) != 0) goto fail;
    } else {
        if (parse_config(d, buf, got) == 0) goto fail;     // nada que a gente use: solta
    }
    return 0;

fail:
    // passo: 1 descritor inicial, 2 endereco, 3 descritor completo, 4 configuracao,
    //        5 ativar/driver. val = passo*100 + velocidade*10 + porta
    usb_log("falha ao enumerar: passo*100+vel*10+porta =", step * 100 + speed * 10 + port);
    if (d->hcd->dev_gone) d->hcd->dev_gone(d->hcd, d);
    d->used = 0;
    return -1;
}

int usb_attach(UsbHcd *h, int speed, int port) { return attach(h, 0, speed, port); }
int usb_attach_child(UsbDev *hub, int port, int speed) { return attach(hub->hcd, hub, speed, port); }

// Remove um dispositivo e tudo que estiver pendurado nele (se for hub)
static void dev_remove(UsbDev *d) {
    for (int i = 0; i < MAX_DEV; i++)
        if (devs[i].used && devs[i].parent == d) dev_remove(&devs[i]);
    usb_hid_detach(d);
    usb_hub_detach(d);
    if (d->hcd->dev_gone) d->hcd->dev_gone(d->hcd, d);
    d->used = 0;
}

void usb_detach(UsbHcd *h, int port) {
    for (int i = 0; i < MAX_DEV; i++) {
        UsbDev *d = &devs[i];
        if (d->used && d->hcd == h && !d->parent && d->port == port) dev_remove(d);
    }
}

void usb_detach_child(UsbDev *hub, int port) {
    for (int i = 0; i < MAX_DEV; i++) {
        UsbDev *d = &devs[i];
        if (d->used && d->parent == hub && d->port == port) dev_remove(d);
    }
}

int usb_has_child(UsbDev *hub, int port) {
    for (int i = 0; i < MAX_DEV; i++)
        if (devs[i].used && devs[i].parent == hub && devs[i].port == port && devs[i].addr) return 1;
    return 0;
}

// ----------------------------------------------------------------
// Inicializacao e polling
// ----------------------------------------------------------------

void usb_init(void) {
    // Procura controladores USB (classe 0x0C, subclasse 0x03) e escolhe o driver pela
    // interface de programacao: 0x00 UHCI, 0x10 OHCI, 0x20 EHCI. (0x30 xHCI: depois.)
    // Primeiro os EHCI: eles pegam todas as portas e devolvem aos companheiros (UHCI/OHCI)
    // as que tem dispositivo full/low speed. Depois sobem os companheiros e os controladores
    // simples.
    for (int pass = 0; pass < 2; pass++) {
        for (int idx = 0; idx < 32; idx++) {
            uint8_t bus, slot, func;
            if (!pci_find_class(0x0C, 0x03, -1, idx, &bus, &slot, &func)) break;
            uint8_t pi = (uint8_t)(pci_read32(bus, slot, func, 0x08) >> 8);
            int before = nhcd;
            if (pass == 0 && pi == 0x20) ehci_probe(bus, slot, func);
            if (pass == 1 && pi == 0x10) ohci_probe(bus, slot, func);
            if (pass == 1 && pi == 0x00) uhci_probe(bus, slot, func);
            if (pass == 1 && pi == 0x30) usb_log("xHCI encontrado: ainda sem driver", 0);
            if ((pass == 0 && pi == 0x20) || (pass == 1 && (pi == 0x10 || pi == 0x00 || pi == 0x30)) ) {
                if (nseen < MAX_SEEN) {
                    seen[nseen].bus = bus; seen[nseen].slot = slot; seen[nseen].func = func;
                    seen[nseen].pi = pi; seen[nseen].started = (nhcd > before);
                    nseen++;
                }
            }
        }
    }
}

void usb_poll(void) {
    static uint32_t last = 0;
    static int busy = 0;
    if (!nhcd || busy) return;
#ifndef USB_HOST_TEST
    // Enumerar usa timer_sleep (hlt): com interrupcoes desligadas isso travaria o sistema
    uint32_t fl;
    asm volatile ("pushf; pop %0" : "=r"(fl));
    if (!(fl & 0x200)) return;
#endif
    uint32_t now = timer_get_ticks();
    if (now == last) return;           // no maximo 1x por ms
    last = now;
    busy = 1;                          // enumerar chama timer_sleep, nao pode reentrar
    for (int i = 0; i < nhcd; i++)
        if (hcds[i]->poll) hcds[i]->poll(hcds[i]);
    usb_hub_tick();
    usb_hid_tick();
    busy = 0;
}
