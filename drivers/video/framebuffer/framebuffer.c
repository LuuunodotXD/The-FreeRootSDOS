// framebuffer.c — Driver de framebuffer linear VBE (32bpp)
//
// Lê VbeInfo de 0x7E00 (escrita pelo loader em modo real antes de
// entrar em modo protegido). Acessa o framebuffer diretamente como
// ponteiro — funciona sem paginação (virtual == físico).
//
// API compatível com vga12h para facilitar a migração da GUI Balloon:
//   vga12h_pixel(x, y, c)    →  fb_pixel(x, y, fb_palette(c))
//   vga12h_clear(c)          →  fb_clear(fb_palette(c))
//   ... e assim por diante.

#include "framebuffer.h"
#include "vbe.h"
#include "video.h"
#include "font8x8.h"
#include "io.h"
#include <stdint.h>

// ----------------------------------------------------------------
// Estado do driver
// ----------------------------------------------------------------
static uint8_t  *fb_base  = 0;
static uint16_t  fb_w     = 0;
static uint16_t  fb_h     = 0;
static uint16_t  fb_pitch = 0;   // bytes por linha
static uint8_t   fb_bpp   = 0;   // 24 ou 32
static int       fb_ready = 0;

// ----------------------------------------------------------------
// Paleta VGA 16 → RGB 32-bit
// ----------------------------------------------------------------
static const uint32_t palette16[16] = {
    0x000000, // 0  preto
    0x0000AA, // 1  azul
    0x00AA00, // 2  verde
    0x00AAAA, // 3  ciano
    0xAA0000, // 4  vermelho
    0xAA00AA, // 5  magenta
    0xAA5500, // 6  marrom
    0xAAAAAA, // 7  cinza claro
    0x555555, // 8  cinza escuro
    0x5555FF, // 9  azul claro
    0x55FF55, // 10 verde claro
    0x55FFFF, // 11 ciano claro
    0xFF5555, // 12 vermelho claro
    0xFF55FF, // 13 rosa
    0xFFFF55, // 14 amarelo
    0xFFFFFF, // 15 branco
};

uint32_t fb_palette(uint8_t idx) {
    return palette16[idx & 0x0F];
}

// ----------------------------------------------------------------
// Inicialização
// ----------------------------------------------------------------
// fb_init: trocar fb_stride = pitch/4 por pitch em bytes direto
static int fb_drv_init(void) {
    if (!vbe_available()) return -1;
    VbeInfo *vbe = vbe_get_info();
    fb_base   = (uint8_t *)(uintptr_t)vbe->fb_addr;
    fb_w      = vbe->width;
    fb_h      = vbe->height;
    fb_pitch  = vbe->pitch;   // bytes por linha, não words
    fb_bpp    = vbe->bpp;     // 24 ou 32
    fb_ready  = 1;
    return 0;
}

static void fb_set_mode(VideoMode m) {
    (void)m;  // framebuffer já ativo desde o loader, nada a fazer
}

uint16_t fb_width(void)  { return fb_w; }
uint16_t fb_height(void) { return fb_h; }

// ----------------------------------------------------------------
// Pixel único (inline para usar nas primitivas)
// ----------------------------------------------------------------
// put_pixel: decide pelo bpp
static inline void put_pixel(int x, int y, uint32_t c) {
    if (fb_bpp == 32) {
        uint32_t *p = (uint32_t *)(fb_base + (uint32_t)y * fb_pitch
                                            + (uint32_t)x * 4);
        *p = c;   // sem swap — 0x00RRGGBB já é correto para BGRX little-endian
    } else {   // 24bpp
        uint8_t *p = fb_base + (uint32_t)y * fb_pitch
                             + (uint32_t)x * 3;
        p[0] = (c >> 16) & 0xFF;   // Red
        p[1] = (c >>  8) & 0xFF;   // Green
        p[2] =  c        & 0xFF;   // Blue
    }
}

void fb_pixel(int x, int y, uint32_t color) {
    if (!fb_ready) return;
    if ((unsigned)x >= fb_w || (unsigned)y >= fb_h) return;
    put_pixel(x, y, color);
}

// ----------------------------------------------------------------
// Clear
// ----------------------------------------------------------------
// fb_clear: 32bpp rápido (words), 24bpp via put_pixel
void fb_clear(uint32_t color) {
    if (!fb_ready) return;
    if (fb_bpp == 32) {
        uint32_t n = (uint32_t)(fb_pitch / 4) * fb_h;
        volatile uint32_t *p = (volatile uint32_t *)fb_base;
        for (uint32_t i = 0; i < n; i++) p[i] = color;
    } else {
        for (int row = 0; row < fb_h; row++)
            for (int col = 0; col < fb_w; col++)
                put_pixel(col, row, color);
    }
}

// ----------------------------------------------------------------
// Linhas e retângulos
// ----------------------------------------------------------------
// fb_hline: também precisa do bpp
void fb_hline(int x, int y, int len, uint32_t color) {
    if (!fb_ready || y < 0 || y >= fb_h) return;
    if (x < 0) { len += x; x = 0; }
    if (x + len > fb_w) len = fb_w - x;
    if (len <= 0) return;
    if (fb_bpp == 32) {
        volatile uint32_t *row = (volatile uint32_t *)
            (fb_base + (uint32_t)y * fb_pitch + (uint32_t)x * 4);
        for (int i = 0; i < len; i++) row[i] = color;
    } else {
        for (int i = 0; i < len; i++) put_pixel(x + i, y, color);
    }
}

void fb_vline(int x, int y, int len, uint32_t color) {
    if (!fb_ready || x < 0 || x >= fb_w) return;
    if (y < 0) { len += y; y = 0; }
    if (y + len > fb_h) len = fb_h - y;
    for (int i = 0; i < len; i++)
        put_pixel(x, y + i, color);
}

void fb_rect(int x, int y, int w, int h, uint32_t color) {
    if (!fb_ready) return;
    for (int row = y; row < y + h; row++)
        fb_hline(x, row, w, color);
}

void fb_border(int x, int y, int w, int h, uint32_t color) {
    fb_hline(x,         y,         w, color);  // topo
    fb_hline(x,         y + h - 1, w, color);  // base
    fb_vline(x,         y,         h, color);  // esquerda
    fb_vline(x + w - 1, y,         h, color);  // direita
}

// ----------------------------------------------------------------
// Texto (fonte 8×8 de font8x8.h)
// ----------------------------------------------------------------
void fb_char(int x, int y, char ch, uint32_t fg, uint32_t bg) {
    if (!fb_ready) return;
    if ((uint8_t)ch < 32 || (uint8_t)ch > 126) ch = '?';
    const uint8_t *glyph = font8x8_data + ((uint8_t)ch - 32) * 8;
    for (int row = 0; row < 8; row++) {
        uint8_t bits = glyph[row];
        for (int col = 0; col < 8; col++) {
	    uint32_t color = (bits & (1 << col)) ? fg : bg;
            fb_pixel(x + col, y + row, color);
        }
    }
}

void fb_string(int x, int y, const char *s, uint32_t fg, uint32_t bg) {
    if (!fb_ready || !s) return;
    int cx = x;
    while (*s) {
        if (*s == '\n') { y += 8; cx = x; }
        else { fb_char(cx, y, *s, fg, bg); cx += 8; }
        s++;
    }
}

int fb_strpx(const char *s) {
    int len = 0;
    while (*s++) len++;
    return len * 8;
}

void fb_enter(void) {
    if (!vbe_available()) return;
    VbeInfo *vbe = vbe_get_info();

    outw(0x01CE, 0x04); outw(0x01CF, 0x00);          // desabilita primeiro
    outw(0x01CE, 0x01); outw(0x01CF, vbe->width);     // largura
    outw(0x01CE, 0x02); outw(0x01CF, vbe->height);    // altura
    outw(0x01CE, 0x03); outw(0x01CF, vbe->bpp);       // bpp
    outw(0x01CE, 0x04); outw(0x01CF, 0x41);           // enable + linear FB
    fb_clear(0x000000);
}

// ----------------------------------------------------------------
// Save / Restore (para mouse e drag)
// ----------------------------------------------------------------
void fb_save(int x, int y, int w, int h, uint32_t *buf) {
    if (!fb_ready) return;
    int bpp_bytes = fb_bpp / 8;
    for (int row = 0; row < h; row++)
        for (int col = 0; col < w; col++) {
            uint8_t *p = fb_base + (uint32_t)(y+row) * fb_pitch
                                 + (uint32_t)(x+col) * bpp_bytes;
            if (fb_bpp == 32)
                buf[row * w + col] = *(uint32_t *)p;
            else  // 24bpp
                buf[row * w + col] = (uint32_t)p[0]
                                   | ((uint32_t)p[1] << 8)
                                   | ((uint32_t)p[2] << 16);
        }
}

void fb_restore(int x, int y, int w, int h, const uint32_t *buf) {
    if (!fb_ready) return;
    for (int row = 0; row < h; row++)
        for (int col = 0; col < w; col++)
            put_pixel(x + col, y + row, buf[row * w + col]);
}

// ----------------------------------------------------------------
// Registro no HAL de vídeo
// ----------------------------------------------------------------
static VideoDriver fb_drv = {
    "Framebuffer VBE",
    fb_drv_init,
    fb_set_mode,
};

void fb_register(void) { video_register(&fb_drv); }
