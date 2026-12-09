#ifndef GFX_H
#define GFX_H
#include <stdint.h>

// ----------------------------------------------------------------
// Cores — índices 0-15 (mesmos valores que balloon.c já usa)
// Internamente convertidos para RGB 32-bit via fb_palette() no VBE
// ----------------------------------------------------------------
#define C_BLACK    0
#define C_BLUE     1
#define C_GREEN    2
#define C_CYAN     3
#define C_RED      4
#define C_MAGENTA  5
#define C_BROWN    6
#define C_LGRAY    7
#define C_DGRAY    8
#define C_LBLUE    9
#define C_LGREEN  10
#define C_LCYAN   11
#define C_LRED    12
#define C_PINK    13
#define C_YELLOW  14
#define C_WHITE   15

// ----------------------------------------------------------------
// Dimensões da tela — dinâmicas (VBE) ou fixas (VGA 12h)
// Substituem VGA12_W e VGA12_H em balloon.c
// ----------------------------------------------------------------
int gfx_w(void);
int gfx_h(void);

// Redireciona VGA12_W/VGA12_H existentes no balloon.c
#ifdef VGA12_W
#undef VGA12_W
#endif
#ifdef VGA12_H
#undef VGA12_H
#endif
#define VGA12_W  gfx_w()
#define VGA12_H  gfx_h()

// ----------------------------------------------------------------
// Entrada e saída do modo gráfico
// ----------------------------------------------------------------
void gfx_enter(void);   // ativa VBE ou VGA 12h conforme disponível
void gfx_leave(void);   // volta ao modo texto (chama vga_set_text_mode)

// ----------------------------------------------------------------
// Primitivas — mesma assinatura que vga12h_*, cor como índice 0-15
// ----------------------------------------------------------------
void gfx_pixel (int x, int y, uint8_t c);
void gfx_clear (uint8_t c);
void gfx_hline (int x, int y, int len, uint8_t c);
void gfx_vline (int x, int y, int len, uint8_t c);
void gfx_rect  (int x, int y, int w, int h, uint8_t c);
void gfx_border(int x, int y, int w, int h, uint8_t c);
void gfx_char  (int x, int y, char ch, uint8_t fg, uint8_t bg);
void gfx_string(int x, int y, const char *s, uint8_t fg, uint8_t bg);
int  gfx_strpx (const char *s);

// ----------------------------------------------------------------
// Save/Restore — buffer uint32_t (tamanho w*h elementos)
// Funciona nos dois modos: VBE usa fb_save; VGA12h faz conversão
// interna. Buffer deve ter GFX_SAVE_SIZE(w,h) elementos uint32_t.
// ----------------------------------------------------------------
void gfx_save   (int x, int y, int w, int h, uint32_t *buf);
void gfx_restore(int x, int y, int w, int h, const uint32_t *buf);
#define GFX_SAVE_SIZE(w, h)  ((w) * (h))

#endif
