#ifndef SNAKE_H
#define SNAKE_H
#include <stdint.h>

// Jogo da cobrinha (Cobrinha, no Balloon).
// Setas ou WASD movem; P ou Espaco pausa; N jogo novo; M troca o modo (paredes matam / atravessa);
// 1, 2 e 3 escolhem a velocidade.

#define SN_COLS    20
#define SN_ROWS    18
#define SN_CELL    12          // px por celula
#define SN_HEADER  26          // faixa de placar em cima do campo

void snake_init(void);
// Pinta o jogo inteiro (fundo cinza incluso / a janela ja pintou o cinza)
void snake_draw(int x, int y, int w, int h);
void snake_draw_on_bg(int x, int y, int w, int h);

// Tecla: 2 = algo mudou, chamar snake_flush; 0 = nada mudou (seta com o jogo parado, por exemplo)
// ou nao e com a gente (Esc fecha a janela)
int  snake_key(int key);

// Relogio do jogo: chamar sempre que der (quase de graca). 'focus' = a janela esta na frente
// (sem foco o jogo pausa sozinho). Devolve 0 = nada mudou, 1 = algo mudou (snake_flush).
int  snake_pulse(uint32_t now_ms, int focus);

// Pinta so o que mudou desde a ultima pintura (celulas, placar, caixa de mensagem);
// jogo novo repinta o campo todo
void snake_flush(int x, int y, int w, int h);

// Tamanho da janela (largura inteira; altura sem a barra de titulo)
void snake_window_size(int *w, int *h_no_title);

#endif
