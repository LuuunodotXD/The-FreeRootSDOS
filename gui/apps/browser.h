#ifndef BROWSER_H
#define BROWSER_H
#include <stdint.h>

// Retorno de browser_key()/browser_click() — o que o chamador deve redesenhar.
#define BR_REDRAW_NONE    0   // nenhuma mudança visual
#define BR_REDRAW_URL     1   // só a barra de ferramentas/URL mudou
#define BR_REDRAW_CONTENT 2   // só a área de texto/scrollbar mudou (ex.: scroll)
#define BR_REDRAW_FULL    3   // página nova (navegação): redesenhar a janela

// Callback de redesenho usado DURANTE o carregamento (a navegação bloqueia
// em rede; sem isso a tela ficaria parada até o fim). O balloon.c registra
// uma função que apaga o cursor, repinta a parte pedida e desenha o cursor.
typedef void (*browser_redraw_fn)(int what);
void browser_set_redraw_hook(browser_redraw_fn fn);

// Reseta o estado do navegador. Chamar ao abrir a janela.
void browser_init(void);

// Desenha o conteúdo da janela (toolbar + área de texto + scrollbar).
// x,y,w,h = área interna da janela (sem borda/título).
void browser_draw(int x, int y, int w, int h);

// Igual ao browser_draw, mas sem pintar o fundo cinza da janela (quem chama ja pintou).
void browser_draw_on_bg(int x, int y, int w, int h);

// Só a área de texto + scrollbar (usado em scroll e durante o download).
void browser_draw_content(int x, int y, int w, int h);

// Chamar antes do browser_draw_content quando a janela esta toda a vista: se a pagina so rolou,
// move as linhas que continuam na tela copiando a VRAM (so as novas sao pintadas depois).
void browser_blit_scroll(int x, int y, int w, int h);

// Só a toolbar: botões < > Ir, campo de URL e status de carregamento.
void browser_draw_url(int x, int y, int w);

// Teclado. Retorna BR_REDRAW_*.
//   texto/setas/Home/End/Del/Backspace — editam a URL (com cursor)
//   Enter                              — carrega
//   KEY_UP/KEY_DOWN, KEY_PGUP/KEY_PGDN — rolam a página
// (durante o carregamento, ESC cancela)
int browser_key(int key);

// Clique do mouse (mx,my absolutos; cx,cy,cw,ch = área interna da janela).
// Trata os botões < > Ir, posiciona o cursor na URL e segue links.
// Retorna BR_REDRAW_*.
int browser_click(int mx, int my, int cx, int cy, int cw, int ch);

// Título da página atual (<title>), ou NULL se não houver.
const char *browser_page_title(void);

#endif
