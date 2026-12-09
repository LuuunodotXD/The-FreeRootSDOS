#ifndef FRAMEBUFFER_H
#define FRAMEBUFFER_H
#include <stdint.h>

// Driver de framebuffer linear VBE.
// Substitui vga12h quando VBE está disponível (detecção automática via video HAL).
// Resolução e stride são determinados pelo loader em tempo de boot.

// Paleta VGA 16 cores → RGB 32-bit (para compatibilidade com código existente)
#define FB_BLACK    0x000000u
#define FB_BLUE     0x0000AAu
#define FB_GREEN    0x00AA00u
#define FB_CYAN     0x00AAAAu
#define FB_RED      0xAA0000u
#define FB_MAGENTA  0xAA00AAu
#define FB_BROWN    0xAA5500u
#define FB_LGRAY    0xAAAAAAu
#define FB_DGRAY    0x555555u
#define FB_LBLUE    0x5555FFu
#define FB_LGREEN   0x55FF55u
#define FB_LCYAN    0x55FFFFu
#define FB_LRED     0xFF5555u
#define FB_PINK     0xFF55FFu
#define FB_YELLOW   0xFFFF55u
#define FB_WHITE    0xFFFFFFu

// Converte índice de cor VGA 0–15 para RGB 32-bit
uint32_t fb_palette(uint8_t idx);

// Inicializa o driver lendo VbeInfo de 0x7E00.
// Retorna 0 se VBE disponível, -1 se não.
int fb_init(void);

// Dimensões do framebuffer ativo
uint16_t fb_width(void);
uint16_t fb_height(void);

// Primitivas de desenho (color = 0x00RRGGBB)
void fb_pixel  (int x, int y, uint32_t color);
void fb_clear  (uint32_t color);
void fb_hline  (int x, int y, int len,         uint32_t color);
void fb_vline  (int x, int y, int len,         uint32_t color);
void fb_rect   (int x, int y, int w, int h,    uint32_t color);
void fb_border (int x, int y, int w, int h,    uint32_t color);
void fb_char   (int x, int y, char ch,         uint32_t fg, uint32_t bg);
void fb_string (int x, int y, const char *s,   uint32_t fg, uint32_t bg);

// Largura em pixels de uma string (8px por caractere)
int fb_strpx(const char *s);

// Salva/restaura retângulo (para cursor do mouse e drag de janelas)
// buf deve ter fb_save_size(w, h) bytes
void fb_save   (int x, int y, int w, int h, uint32_t *buf);
void fb_restore(int x, int y, int w, int h, const uint32_t *buf);
#define fb_save_size(w, h)  ((w) * (h))   // uint32_t por pixel

// Registro no HAL de vídeo — chamar antes de video_init()
void fb_register(void);
void fb_enter(void);

#endif
