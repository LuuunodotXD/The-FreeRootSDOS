#ifndef MINESWEEPER_H
#define MINESWEEPER_H
#include <stdint.h>

// Nivel padrao (Iniciante): serve pra calcular o tamanho da janela quando ela abre
#define MS_COLS   9
#define MS_ROWS   9
#define MS_MINES  10
// Maior campo possivel (Especialista: 30 x 16) e quantos niveis existem
#define MS_MAXC       30
#define MS_MAXR       16
#define MS_NLEVELS     4
#define MS_WIN_MIN_W 150   // o cabecalho (minas, nivel, carinha, tempo) precisa de pelo menos isso
#define MS_CELL   16   // px por célula
#define HEADER_H   28

void ms_init(void);
void ms_draw(int x, int y, int w, int h);
// Igual ao ms_draw, mas sem pintar o fundo (a janela ja esta com o cinza de fundo)
void ms_draw_on_bg(int x, int y, int w, int h);
void ms_click(int sx, int sy, int cx, int cy, int cw, int ch, int right);
// Teclado: setas, Espaco/Enter (revela), F (bandeira), N (novo jogo). 1 = tratou a tecla (repintar)
void ms_flush(int x, int y, int w, int h);   // repinta so o que mudou desde a ultima pintura
int  ms_pending(void);                        // 1 = tem o que repintar (incluindo o tempo)
int ms_key(int key);   // 1 = repintar, 2 = trocou de nivel (janela muda de tamanho)

// Niveis: 0 Mini 6x6, 1 Iniciante 9x9, 2 Intermediario 16x16, 3 Especialista 30x16
int         ms_level(void);
const char *ms_level_name(void);
void        ms_set_level(int idx);                 // troca e comeca um jogo novo
void        ms_window_size(int *w, int *h_no_title);   // tamanho da janela pro nivel atual
int         ms_level_hit(int sx, int sy, int cx, int cy);   // clique no botao de nivel do cabecalho
// sx,sy = coordenadas na tela; cx,cy = origem do conteúdo da janela
// right: 0=esquerdo, 1=direito

#endif
