// usb.h -- nucleo USB do FreeRootSDOS (teclado e mouse HID por enquanto)
//
// Divisao de trabalho:
//   usb.c      enumeracao (descritores, endereco, configuracao) e registro de controladores
//   usb_hid.c  teclado/mouse "boot protocol" -> keyboard_feed() / mouse_inject()
//   ohci.c     controlador OHCI (86Box, QEMU, placas antigas)
//   (depois)   ehci.c + hub.c para PCs modernos, uhci.c opcional
#ifndef USB_H
#define USB_H
#include <stdint.h>

#define USB_LOW   0
#define USB_FULL  1
#define USB_HIGH  2

typedef struct UsbHcd UsbHcd;
typedef struct UsbDev UsbDev;

// Chamado pelo controlador quando chega um pacote numa endpoint de interrupcao
typedef void (*UsbIntCb)(void *ctx, const uint8_t *buf, int len);

struct UsbDev {
    UsbHcd *hcd;
    uint8_t used;
    uint8_t addr;      // 0 durante a enumeracao, depois 1..N
    uint8_t speed;     // USB_LOW / USB_FULL / USB_HIGH
    uint8_t port;      // porta onde esta ligado (do root hub, ou do hub pai)
    uint8_t ep0_mps;   // tamanho maximo de pacote da endpoint 0
    UsbDev *parent;    // hub pai (0 = ligado direto no controlador)
};

// Cada controlador (OHCI, EHCI...) preenche isto e se registra com usb_hcd_register()
struct UsbHcd {
    const char *name;
    void *priv;
    // Transferencia de controle completa (SETUP + DATA + STATUS). A direcao vem do bit 7
    // de setup[0]. Devolve bytes transferidos no DATA (>= 0) ou < 0 em erro.
    int  (*control)(UsbHcd *h, UsbDev *d, const uint8_t *setup, void *data, int len);
    // Comeca a ler uma endpoint de interrupcao IN em loop; cb e chamado a cada pacote
    int  (*int_start)(UsbHcd *h, UsbDev *d, int ep, int mps, int interval, UsbIntCb cb, void *ctx);
    // Dispositivo foi removido: o controlador solta as endpoints dele
    void (*dev_gone)(UsbHcd *h, UsbDev *d);
    // Chamado de usb_poll(): detecta plug/unplug e trata os pacotes chegados
    void (*poll)(UsbHcd *h);
};

// ---- Diagnostico (comando "usb" do shell) ----
typedef struct {
    const char *hcd;       // nome do controlador
    uint8_t addr, speed, port;
    uint8_t parent_addr;   // 0 = ligado direto no controlador
    uint8_t is_hub;
    uint8_t kind;          // 0 nenhum driver, 1 teclado, 2 mouse
    uint32_t pkts;         // relatorios HID recebidos
} UsbDevInfo;
int         usb_dev_info(int index, UsbDevInfo *out);     // index = 0.. ; 0 se acabou
int         usb_seen_count(void);                          // controladores USB achados no PCI
int         usb_seen_info(int i, uint8_t *bus, uint8_t *slot, uint8_t *func, uint8_t *pi, int *started);
void        usb_log(const char *msg, int val);             // anota um motivo de falha (guarda os 12 ultimos)
int         usb_log_count(void);
const char *usb_log_get(int i, int *val);
int         usb_hid_info(UsbDev *d, int *proto, uint32_t *pkts);
int         usb_hub_is(UsbDev *d);

// ---- API do sistema ----
void usb_init(void);        // acha os controladores no PCI e enumera o que estiver ligado
void usb_poll(void);        // chamar sempre que der (limita a si mesmo a 1x por ms)
int  usb_hcd_count(void);   // controladores ativos
int  usb_dev_count(void);   // dispositivos enumerados

// ---- API para os controladores ----
int  usb_hcd_register(UsbHcd *h);
int  usb_attach(UsbHcd *h, int speed, int port);   // enumera um dispositivo recem-ligado no root hub
void usb_detach(UsbHcd *h, int port);              // remove o que estava naquela porta do root hub
int  usb_attach_child(UsbDev *hub, int port, int speed);   // idem, numa porta de um hub
void usb_detach_child(UsbDev *hub, int port);
int  usb_has_child(UsbDev *hub, int port);
void *usb_dma_alloc(uint32_t size, uint32_t align);  // memoria fisica contigua (< 4 GiB)

// ---- API do hub (hub.c) ----
int  usb_hub_attach(UsbDev *d, const uint8_t *cfg, int cfglen);   // 0 = ok
void usb_hub_detach(UsbDev *d);
void usb_hub_tick(void);    // atende portas com mudanca (liga/desliga de dispositivos)

// ---- API do HID (usb_hid.c) ----
// proto: 1 = teclado, 2 = mouse
int  usb_hid_attach(UsbDev *d, int iface, int proto, int ep, int mps, int interval);
void usb_hid_detach(UsbDev *d);
void usb_hid_tick(void);    // repeticao de tecla

// Controle ajudante para quem ja tem o UsbDev
int  usb_control(UsbDev *d, uint8_t rt, uint8_t rq, uint16_t val, uint16_t idx,
                 void *data, uint16_t len);

// Entrada do ehci.c
void ehci_probe(uint8_t bus, uint8_t slot, uint8_t func);
UsbHcd *ehci_start(volatile uint8_t *base);    // usado tambem pelo teste no host

// Entrada do uhci.c
void uhci_probe(uint8_t bus, uint8_t slot, uint8_t func);
UsbHcd *uhci_start(uint16_t io);               // usado tambem pelo teste no host

// Entrada do ohci.c
void ohci_probe(uint8_t bus, uint8_t slot, uint8_t func);
UsbHcd *ohci_start(volatile uint32_t *regs);   // usado tambem pelo teste no host
#endif
