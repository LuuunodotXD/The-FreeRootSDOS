#ifndef UI_H
#define UI_H
// ui.h — pecinhas de interface compartilhadas (botao, campo, grupo, barra de rolagem...).
//
// Todas as janelas do Balloon e o navegador usam estas funcoes, entao o visual fica
// igual em todo lugar: fundo cinza claro, relevo branco/cinza-escuro, campos brancos
// afundados e azul so como destaque. Mudou o estilo aqui, mudou em todas as janelas.
//
// So dependem do vga12h. As coordenadas sao sempre em pixels da tela.
#include <stdint.h>

// ---- Cores padrao (indices da paleta de 16 cores) ----
#define UI_BG        7     // fundo das janelas (cinza claro)
#define UI_TEXT      0     // texto normal
#define UI_DIM       8     // texto secundario / desabilitado
#define UI_LIGHT     15    // lado iluminado do relevo
#define UI_DARK      8     // lado sombreado do relevo
#define UI_FIELD     15    // fundo de campos e listas
#define UI_ACCENT    1     // azul de destaque (selecao, titulo)
#define UI_OK        2     // verde (estado bom)
#define UI_BAD       4     // vermelho (estado ruim)

// ---- Medidas padrao ----
#define UI_PAD       6     // margem interna das janelas
#define UI_ROW_H     14    // altura de uma linha de lista
#define UI_FIELD_H   16    // altura de um campo de uma linha
#define UI_BTN_H     18    // altura de um botao
#define UI_SB_W      12    // largura da barra de rolagem

// Caixa com relevo de 1 pixel; raised=1 sai da tela, 0 afunda. Pinta o miolo com fill
// (use UI_BG ou UI_FIELD).
void ui_bevel(int x, int y, int w, int h, uint8_t fill, int raised);

// Campo/lista afundado (relevo duplo, miolo branco). Area util: (x+2, y+2, w-4, h-4).
void ui_field(int x, int y, int w, int h);

// Botao com rotulo centralizado; pressed=1 desenha apertado.
void ui_button(int x, int y, int w, int h, const char *label, int pressed);

// Linha "gravada" (cinza escuro + branco embaixo) pra separar partes.
void ui_hsep(int x, int y, int w);

// Moldura com titulo no canto (agrupa campos relacionados).
void ui_group(int x, int y, int w, int h, const char *title);

// Texto sem fundo (herda o cinza da janela)
void ui_label(int x, int y, const char *s, uint8_t fg);

// Barra de estado: segmento afundado de 1 pixel com texto
void ui_status(int x, int y, int w, int h, const char *s);

// Luzinha redonda de 8x8 (estado ligado/desligado)
void ui_led(int x, int y, uint8_t color);

// Barra de rolagem vertical (largura UI_SB_W). total = quantas linhas existem, vis = quantas
// cabem, pos = primeira linha visivel.
void ui_scrollbar(int x, int y, int h, int total, int vis, int pos);

// Clique numa barra de rolagem desenhada por ui_scrollbar: devolve a nova posicao da lista
// (ja limitada a [0, total-vis]) ou -1 se o clique caiu fora dela. my = y do clique.
int  ui_scrollbar_click(int x, int y, int h, int total, int vis, int pos, int mx, int my);

// Triangulo apontando pra cima(dir=0), baixo(1), esquerda(2) ou direita(3), centrado em (cx,cy)
void ui_arrow(int cx, int cy, int dir, uint8_t c);

#endif
