// gfx.c — Camada gráfica unificada
//
// Roteia para Framebuffer VBE (32bpp) ou VGA 12h (16 cores planar)
// dependendo de vbe_available(). balloon.c usa apenas gfx_* e nunca
// chama vga12h_* ou fb_* diretamente.

#include "vbe.h"
#include "framebuffer.h"
#include "vga12h.h"   // include ANTES do gfx.h para VGA12_W não ser redefinido aqui
#include "vga_mode.h"
#include "gfx.h"      // por último — redefine VGA12_W mas só afeta quem incluir gfx.h

// ----------------------------------------------------------------
// Dimensões da tela ativa
// ----------------------------------------------------------------
//int gfx_w(void) { return vbe_available() ? (int)fb_width()  : 640; }
//int gfx_h(void) { return vbe_available() ? (int)fb_height() : 480; }

// ----------------------------------------------------------------
// Entrada e saída
// ----------------------------------------------------------------
void gfx_enter(void) {
    vga_set_mode12h();   // Balloon fica em VGA 12h por enquanto
                          // VBE fica reservado para um update futuro dedicado
}

void gfx_leave(void) {
    vga_set_text_mode();
}

// ----------------------------------------------------------------
// Primitivas de desenho
// ----------------------------------------------------------------
void gfx_pixel(int x, int y, uint8_t c)                    { vga12h_pixel(x, y, c); }
void gfx_clear(uint8_t c)                                   { vga12h_clear(c); }
void gfx_hline(int x, int y, int len, uint8_t c)            { vga12h_hline(x, y, len, c); }
void gfx_vline(int x, int y, int len, uint8_t c)            { vga12h_vline(x, y, len, c); }
void gfx_rect(int x, int y, int w, int h, uint8_t c)        { vga12h_rect(x, y, w, h, c); }
void gfx_border(int x, int y, int w, int h, uint8_t c)      { vga12h_border(x, y, w, h, c); }
void gfx_char(int x, int y, char ch, uint8_t fg, uint8_t bg){ vga12h_char(x, y, ch, fg, bg); }
void gfx_string(int x, int y, const char *s, uint8_t fg, uint8_t bg) { vga12h_string(x, y, s, fg, bg); }
int  gfx_strpx(const char *s)                                { return vga12h_strpx(s); }

void gfx_save(int x, int y, int w, int h, uint32_t *buf) {
    vga12h_save(x, y, w, h, (uint8_t *)buf);
}
void gfx_restore(int x, int y, int w, int h, const uint32_t *buf) {
    vga12h_restore(x, y, w, h, (const uint8_t *)buf);
}

int gfx_w(void) { return 640; }
int gfx_h(void) { return 480; }

// ----------------------------------------------------------------
// Save/Restore
//
// VBE: usa fb_save/restore com buffer uint32_t diretamente.
//
// VGA 12h: dados planares são gravados no início do buffer uint32_t
// (que é grande o suficiente — w*h*4 bytes >= VGA12H_SAVE_SIZE(w,h)).
// O cast para uint8_t funciona porque o buffer é alinhado e tem
// espaço suficiente para os dois formatos em qualquer caso de uso
// do balloon.c.
// ----------------------------------------------------------------
// Inativo no momento
/* void gfx_save(int x, int y, int w, int h, uint32_t *buf) {
    if (vbe_available()) {
        fb_save(x, y, w, h, buf);
    } else {
        vga12h_save(x, y, w, h, (uint8_t *)buf);
    }
}

void gfx_restore(int x, int y, int w, int h, const uint32_t *buf) {
    if (vbe_available()) {
        fb_restore(x, y, w, h, buf);
    } else {
        vga12h_restore(x, y, w, h, (const uint8_t *)buf);
    }
} */
