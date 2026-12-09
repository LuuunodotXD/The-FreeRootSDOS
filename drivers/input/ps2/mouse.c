// mouse.c — driver PS/2 para modo gráfico
#include "mouse.h"
#include "io.h"
#include "usb.h"

// ----------------------------------------------------------------
// PS/2 helpers
// ----------------------------------------------------------------

// Esperas com limite curto. Em PCs sem porta PS/2 (so USB) o controlador nao existe: a porta
// 0x64 le 0xFF, o bit "buffer ocupado" nunca zera e cada espera gastava 100 mil leituras
// (e em placas que emulam PS/2 por SMI cada leitura e lenta) -- o Balloon demorava minutos pra abrir.
// Agora cada espera devolve 0 se estourar, e o init desiste na primeira falha.
static int ps2_wait_in(void)  { int t = 2000; while ((inb(0x64) & 0x02) && t-- > 0); return t > 0; }
static int ps2_wait_out(void) { int t = 2000; while (!(inb(0x64) & 0x01) && t-- > 0); return t > 0; }

static int mouse_send(uint8_t byte) {
    if (!ps2_wait_in()) return 0;
    outb(0x64, 0xD4);                        // proximo byte vai ao mouse
    if (!ps2_wait_in()) return 0;
    outb(0x60, byte);
    return 1;
}

static int mouse_recv(uint8_t *out) {
    if (!ps2_wait_out()) return 0;
    *out = inb(0x60);
    return 1;
}

// ----------------------------------------------------------------
// Estado
// ----------------------------------------------------------------

static volatile int mx = 320, my = 240;
static int          max_x = 639, max_y = 479;
static volatile int mbtn = 0;
static volatile int mdirty = 0;

static volatile uint8_t pkt[3];
static volatile int     pkt_state = 0;

// ----------------------------------------------------------------
// Inicialização
// ----------------------------------------------------------------

static void mouse_init_body(void) {
    // Sem controlador PS/2 (porta 0x64 flutuando em 0xFF): nada a fazer, o mouse vem pelo USB
    if (inb(0x64) == 0xFF) return;

    uint8_t r;
    // 1. Habilita dispositivo auxiliar
    if (!ps2_wait_in()) return;
    outb(0x64, 0xA8);

    // 2. Habilita IRQ12 no byte de comando do controlador
    if (!ps2_wait_in()) return;
    outb(0x64, 0x20);
    uint8_t status = 0x47;                   // padrao tipico, caso a resposta nao venha
    if (mouse_recv(&r)) status = r;
    status |= 0x02;
    if (!ps2_wait_in()) return;
    outb(0x64, 0x60);
    if (!ps2_wait_in()) return;
    outb(0x60, status);

    // 3. Defaults + enable (cada um responde com ACK; a leitura e so "se der")
    if (!mouse_send(0xF6)) return;
    mouse_recv(&r);
    if (!mouse_send(0xF4)) return;
    mouse_recv(&r);
}

void mouse_init(void) {
    // Interrupcoes desligadas durante o init: senao os handlers de teclado/mouse engolem as
    // respostas do controlador (ACK, byte de comando) antes de a gente le-las.
    uint32_t fl;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(fl) : : "memory");
    mouse_init_body();
    if (fl & 0x200) __asm__ volatile("sti" : : : "memory");
}

// ----------------------------------------------------------------
// IRQ12 — chamado pelo stub em idt.c
// ----------------------------------------------------------------

void mouse_irq(void) {
    // So le o byte se ele existe e e do mouse (mesma protecao do teclado: a IRQ pode
    // chegar sem dado, ou o dado ser do teclado)
    uint8_t st = inb(0x64);
    if ((st & 0x21) != 0x21) {
        outb(0x20, 0x20); outb(0xA0, 0x20);
        return;
    }
    uint8_t data = inb(0x60);

    // Valida primeiro byte: bit 3 deve ser 1
    if (pkt_state == 0 && !(data & 0x08)) {
        outb(0x20, 0x20); outb(0xA0, 0x20);
        return;
    }

    pkt[pkt_state++] = data;

    if (pkt_state == 3) {
        pkt_state = 0;

        int dx =  (int8_t)pkt[1];
        int dy = -(int8_t)pkt[2]; // eixo Y invertido no PS/2

        mx += dx;
        my += dy;

	if (mx < 0)      mx = 0;
	if (mx > max_x)  mx = max_x;
	if (my < 0)      my = 0;
	if (my > max_y)  my = max_y;
        mbtn   = pkt[0] & 0x07;
        mdirty = 1;
    }

    outb(0x20, 0x20); // EOI PIC1
    outb(0xA0, 0x20); // EOI PIC2
}

// ----------------------------------------------------------------
// API pública
// ----------------------------------------------------------------

void mouse_inject(int dx, int dy, int buttons) {
    uint32_t fl;
    asm volatile ("pushf; pop %0; cli" : "=r"(fl) : : "memory");
    mx += dx;
    my += dy;
    if (mx < 0)     mx = 0;
    if (mx > max_x) mx = max_x;
    if (my < 0)     my = 0;
    if (my > max_y) my = max_y;
    mbtn   = buttons & 0x07;
    mdirty = 1;
    asm volatile ("push %0; popf" : : "r"(fl) : "memory", "cc");
}

int mouse_x(void)       { return mx;     }
int mouse_y(void)       { return my;     }
int mouse_buttons(void) { return mbtn;   }
int mouse_moved(void)   { usb_poll(); int d = mdirty; mdirty = 0; return d; }

// Adaptação para o modo VESA
void mouse_set_bounds(int w, int h) {
    max_x = w - 1;
    max_y = h - 1;
    if (mx > max_x) mx = max_x;
    if (my > max_y) my = max_y;
}

void mouse_set_pos(int x, int y) {
    mx = x;
    my = y;
}
