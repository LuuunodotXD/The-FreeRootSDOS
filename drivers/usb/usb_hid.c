// usb_hid.c -- teclado e mouse USB no "boot protocol"
//
// O teclado vira scancodes set 1 (os mesmos do PS/2) e entra no keyboard.c por
// keyboard_feed(): assim shift/alt/ctrl, layout e KEY_* funcionam sem mexer em mais nada.
// O mouse manda deslocamento relativo pro mouse.c por mouse_inject().
#include "usb.h"
#include "keyboard.h"
#include "mouse.h"
#include "idt.h"

#define MAX_HID 4

typedef struct {
    UsbDev  *dev;
    uint8_t  proto;        // 1 teclado, 2 mouse
    uint8_t  prev[8];      // ultimo relatorio do teclado
    uint8_t  rep_usage;    // tecla em repeticao (0 = nenhuma)
    uint32_t rep_next;     // quando repete de novo (ticks)
    uint32_t pkts;         // relatorios recebidos (diagnostico)
    uint8_t  led;          // ultimo estado de LED enviado ao teclado
} Hid;

static uint8_t caps;       // Caps Lock (acompanha o toggle que o keyboard.c faz)

static Hid hids[MAX_HID];

// ----------------------------------------------------------------
// Tabela usage HID (pagina 0x07) -> scancode set 1. Bit 8 (0x100) = prefixo E0.
// ----------------------------------------------------------------
static const uint16_t usage_to_sc[0x66] = {
    [0x04]=0x1E,[0x05]=0x30,[0x06]=0x2E,[0x07]=0x20,[0x08]=0x12,[0x09]=0x21,[0x0A]=0x22,
    [0x0B]=0x23,[0x0C]=0x17,[0x0D]=0x24,[0x0E]=0x25,[0x0F]=0x26,[0x10]=0x32,[0x11]=0x31,
    [0x12]=0x18,[0x13]=0x19,[0x14]=0x10,[0x15]=0x13,[0x16]=0x1F,[0x17]=0x14,[0x18]=0x16,
    [0x19]=0x2F,[0x1A]=0x11,[0x1B]=0x2D,[0x1C]=0x15,[0x1D]=0x2C,
    [0x1E]=0x02,[0x1F]=0x03,[0x20]=0x04,[0x21]=0x05,[0x22]=0x06,[0x23]=0x07,[0x24]=0x08,
    [0x25]=0x09,[0x26]=0x0A,[0x27]=0x0B,
    [0x28]=0x1C,[0x29]=0x01,[0x2A]=0x0E,[0x2B]=0x0F,[0x2C]=0x39,[0x2D]=0x0C,[0x2E]=0x0D,
    [0x2F]=0x1A,[0x30]=0x1B,[0x31]=0x2B,[0x32]=0x2B,[0x33]=0x27,[0x34]=0x28,[0x35]=0x29,
    [0x36]=0x33,[0x37]=0x34,[0x38]=0x35,[0x39]=0x3A,
    [0x3A]=0x3B,[0x3B]=0x3C,[0x3C]=0x3D,[0x3D]=0x3E,[0x3E]=0x3F,[0x3F]=0x40,[0x40]=0x41,
    [0x41]=0x42,[0x42]=0x43,[0x43]=0x44,[0x44]=0x57,[0x45]=0x58,
    [0x47]=0x46,
    [0x49]=0x152,[0x4A]=0x147,[0x4B]=0x149,[0x4C]=0x153,[0x4D]=0x14F,[0x4E]=0x151,
    [0x4F]=0x14D,[0x50]=0x14B,[0x51]=0x150,[0x52]=0x148,
    [0x53]=0x45,[0x54]=0x135,[0x55]=0x37,[0x56]=0x4A,[0x57]=0x4E,[0x58]=0x11C,
    [0x59]=0x4F,[0x5A]=0x50,[0x5B]=0x51,[0x5C]=0x4B,[0x5D]=0x4C,[0x5E]=0x4D,
    [0x5F]=0x47,[0x60]=0x48,[0x61]=0x49,[0x62]=0x52,[0x63]=0x53,
    [0x64]=0x56,[0x65]=0x15D,
};

// Modificadores (byte 0 do relatorio): LCtrl LShift LAlt LGui RCtrl RShift RAlt RGui
static const uint16_t mod_to_sc[8] = { 0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C };

static void emit(uint16_t sc, int down) {
    if (!sc) return;
    uint8_t code = (uint8_t)(sc & 0xFF);
    keyboard_feed((sc & 0x100) != 0, down ? code : (uint8_t)(code | 0x80));
}

static int in_report(const uint8_t *r, uint8_t usage) {
    for (int i = 2; i < 8; i++) if (r[i] == usage) return 1;
    return 0;
}

static void kbd_report(void *ctx, const uint8_t *r, int len) {
    Hid *h = ctx;
    h->pkts++;
    if (len < 8) return;
    if (r[2] == 1) return;               // ErrorRollOver: teclas demais, ignora o relatorio

    // ordem: modificadores apertados -> teclas soltas -> teclas apertadas -> modificadores
    // soltos. Assim Shift+A chega como shift, A e (na soltura) A, shift, igual ao PS/2.
    uint8_t diff = r[0] ^ h->prev[0];
    for (int b = 0; b < 8; b++)
        if ((diff & (1 << b)) && (r[0] & (1 << b))) emit(mod_to_sc[b], 1);

    // teclas soltas
    for (int i = 2; i < 8; i++) {
        uint8_t u = h->prev[i];
        if (u > 3 && u < 0x66 && !in_report(r, u)) {
            emit(usage_to_sc[u], 0);
            if (h->rep_usage == u) h->rep_usage = 0;
        }
    }
    // teclas apertadas (a ultima vira a candidata a repeticao, como no PS/2)
    for (int i = 2; i < 8; i++) {
        uint8_t u = r[i];
        if (u > 3 && u < 0x66 && !in_report(h->prev, u)) {
            emit(usage_to_sc[u], 1);
            if (u == 0x39) caps ^= 2;                    // Caps Lock: bit 1 do relatorio de LED
            h->rep_usage = u;
            h->rep_next  = timer_get_ticks() + 500;      // atraso inicial de 500 ms
        }
    }
    for (int b = 0; b < 8; b++)
        if ((diff & (1 << b)) && !(r[0] & (1 << b))) emit(mod_to_sc[b], 0);
    for (int i = 0; i < 8; i++) h->prev[i] = r[i];
}

static void mouse_report(void *ctx, const uint8_t *r, int len) {
    ((Hid *)ctx)->pkts++;
    if (len < 3) return;
    mouse_inject((int8_t)r[1], (int8_t)r[2], r[0] & 0x07);     // dy positivo = pra baixo
}

// Repeticao de tecla por software (o teclado USB nao repete sozinho)
void usb_hid_tick(void) {
    uint32_t now = timer_get_ticks();
    for (int i = 0; i < MAX_HID; i++) {
        Hid *h = &hids[i];
        if (h->dev && h->proto == 1 && h->rep_usage && (int32_t)(now - h->rep_next) >= 0) {
            emit(usage_to_sc[h->rep_usage], 1);
            h->rep_next = now + 33;                       // ~30 repeticoes por segundo
        }
        // LED do Caps Lock: fora do callback do controlador, pra nao aninhar transferencias
        if (h->dev && h->proto == 1 && h->led != caps) {
            uint8_t v = caps;
            h->led = caps;
            usb_control(h->dev, 0x21, 0x09, 0x0200, 0, &v, 1);   // SET_REPORT(saida), id 0
        }
    }
}

int usb_hid_attach(UsbDev *d, int iface, int proto, int ep, int mps, int interval) {
    Hid *h = 0;
    for (int i = 0; i < MAX_HID; i++) if (!hids[i].dev) { h = &hids[i]; break; }
    if (!h) return -1;

    // Pede o boot protocol (relatorio fixo de 8 bytes / 3 bytes) e silencia o idle
    usb_control(d, 0x21, 0x0B, 0, (uint16_t)iface, 0, 0);       // SET_PROTOCOL(boot)
    usb_control(d, 0x21, 0x0A, 0, (uint16_t)iface, 0, 0);       // SET_IDLE(0): so manda se mudar

    for (int i = 0; i < 8; i++) h->prev[i] = 0;
    h->rep_usage = 0;
    h->pkts = 0;
    h->led = 0;
    h->proto = (uint8_t)proto;
    h->dev   = d;
    if (!d->hcd->int_start(d->hcd, d, ep, mps, interval,
                           proto == 1 ? kbd_report : mouse_report, h)) {
        return 0;
    }
    h->dev = 0;
    return -1;
}

void usb_hid_detach(UsbDev *d) {
    for (int i = 0; i < MAX_HID; i++) {
        Hid *h = &hids[i];
        if (h->dev != d) continue;
        if (h->proto == 1) {
            // solta tudo que estava apertado, senao o Alt/Shift fica "preso" no sistema
            for (int k = 0; k < 8; k++) if ((h->prev[0] >> k) & 1) emit(mod_to_sc[k], 0);
            for (int k = 2; k < 8; k++) {
                uint8_t u = h->prev[k];
                if (u > 3 && u < 0x66) emit(usage_to_sc[u], 0);
            }
        } else {
            mouse_inject(0, 0, 0);     // solta botoes
        }
        h->dev = 0;
    }
}

int usb_hid_info(UsbDev *d, int *proto, uint32_t *pkts) {
    for (int i = 0; i < MAX_HID; i++)
        if (hids[i].dev == d) { *proto = hids[i].proto; *pkts = hids[i].pkts; return 1; }
    return 0;
}
