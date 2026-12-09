// vga12h.h — primitivas de desenho em modo 12h (640×480, 16 cores)
// Modo planar: 4 bitplanes, 1 bit por pixel por plano.
// Byte em 0xA0000 + y*80 + x/8; bit (7 - x%8) = pixel x no plano.
#ifndef VGA12H_H
#define VGA12H_H

#include <stdint.h>

#define VGA12_W  640
#define VGA12_H  480

// Primeiras 16 cores da paleta VGA padrão (compatíveis com modo 13h)
#define COL_BLACK    0
#define COL_BLUE     1
#define COL_GREEN    2
#define COL_CYAN     3
#define COL_RED      4
#define COL_MAGENTA  5
#define COL_BROWN    6
#define COL_LGRAY    7
#define COL_DGRAY    8
#define COL_LBLUE    9
#define COL_LGREEN  10
#define COL_LCYAN   11
#define COL_LRED    12
#define COL_WHITE   15

// Cor "sem fundo" para vga12h_string/vga12h_char (so desenha os pontos da letra)
#define VGA12_TRANSPARENT 0xFF

// Area de recorte: o que cair fora dela nao e desenhado. Use pra repintar so um pedaco
// da tela; chame vga12h_clip_reset() quando terminar.
void vga12h_set_clip  (int x, int y, int w, int h);
void vga12h_clip_reset(void);

void vga12h_pixel (int x, int y, uint8_t c);
void vga12h_clear (uint8_t c);
void vga12h_hline (int x, int y, int len, uint8_t c);
void vga12h_vline (int x, int y, int len, uint8_t c);
void vga12h_rect  (int x, int y, int w, int h, uint8_t c);
// Mistura as cores a e b em 16 niveis (0 = so a, 16 = so b) com uma trama de pontos.
// Serve pra fazer degrades com as 16 cores da placa.
void vga12h_rect_dither(int x, int y, int w, int h, uint8_t a, uint8_t b, int level);
void vga12h_border(int x, int y, int w, int h, uint8_t c);
void vga12h_char  (int x, int y, char ch, uint8_t fg, uint8_t bg);
void vga12h_string(int x, int y, const char *s, uint8_t fg, uint8_t bg);
int  vga12h_strpx (const char *s);
void vga12h_string_tr(int x, int y, const char *s, uint8_t fg);   // texto sem fundo
// Fontes novas
void vga12h_mono16(int x, int y, const char *s, uint8_t fg, uint8_t bg);  // 8x16, avanca 8
void vga12h_text  (int x, int y, const char *s, uint8_t fg, uint8_t bg);  // proporcional, altura 12
void vga12h_text_tr(int x, int y, const char *s, uint8_t fg);
int  vga12h_textpx(const char *s);                                          // largura em pixels

// Salva e restaura retângulo (para cursor do mouse)
void vga12h_save   (int x, int y, int w, int h, uint8_t *buf);
void vga12h_restore(int x, int y, int w, int h, const uint8_t *buf);

// Gaveta na memoria de video (fora da tela): guarda um pedaco da tela por latch, sem passar
// pela RAM. Uma so, serve para o cursor do mouse. vsave guarda; vrestore devolve e libera.
// Move o retangulo dy linhas pra cima (dy < 0) ou pra baixo (dy > 0) por latch, qualquer x/w.
// As |dy| linhas liberadas ficam como estavam: quem chama repinta. Nao usa o clip.
void vga12h_scroll_v(int x, int y, int w, int h, int dy);

void vga12h_vsave   (int x, int y, int w, int h);
void vga12h_vrestore(void);

// Carimbo de duas cores (cursor do mouse). a e b: um mapa de bits por linha, bit 15 = esquerda,
// ate 16 de largura. Pinta ca onde a tem bit e cb onde b tem bit; o resto fica como esta.
void vga12h_stamp(int x, int y, int w, int h,
                  const uint16_t *a, uint8_t ca, const uint16_t *b, uint8_t cb);

// Moldura "malha" de espessura t (contorno de arrastar janela): inverte os pontos de um
// tabuleiro ao longo da borda. Chamar de novo com os mesmos argumentos apaga. Esconda o cursor
// do mouse antes de chamar.
void vga12h_xor_frame(int x, int y, int w, int h, int t);

// Tamanho mínimo do buffer para vga12h_save/restore.
// Formato interno: 4 planos × ((w-1)/8 + 2) bytes/linha × h linhas.
#define VGA12H_SAVE_SIZE(w, h)  (4 * ((((w) - 1) >> 3) + 2) * (h))

#endif
