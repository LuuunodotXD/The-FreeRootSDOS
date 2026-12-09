#include "minesweeper.h"
#include "vga12h.h"
#include "idt.h"
#include "keyboard.h"
#include <stdint.h>

// ---- Paleta de números ----
static const uint8_t num_col[9] = {
    0, 1, 2, 12, 9, 4, 3, 0, 8  // 0=unused, 1=blue, 2=green, 3=lred...
};

// ---- Estado do jogo ----
#define MS_HIDDEN   0
#define MS_REVEALED 1
#define MS_FLAGGED  2

#define MS_IDLE    0
#define MS_PLAYING 1
#define MS_WON     2
#define MS_LOST    3

static uint8_t ms_cell[MS_MAXR][MS_MAXC]; // bit7=mina, bits3:0=vizinhos
static uint8_t ms_vis [MS_MAXR][MS_MAXC]; // HIDDEN/REVEALED/FLAGGED
static int     ms_game;
static int     ms_flags;
static int     ms_revealed;
static int     ms_first;  // 1 = ainda não houve primeiro clique
static uint32_t ms_t0;
static int     ms_lost_r, ms_lost_c;  // célula clicada na derrota
static int     ms_cur_r = 4, ms_cur_c = 4;   // cursor do teclado
static int     ms_cur_on;             // 1 depois que o teclado foi usado (so entao o cursor aparece)


// ---- O que ja esta na tela (so repinta o que mudou) ----
static uint8_t  ms_shown[MS_MAXR][MS_MAXC];
static uint32_t ms_hdr_shown;
static int      ms_all = 1;               // 1 = jogo novo ou nivel novo: pinta tudo

// ---- Niveis ----
typedef struct { const char *name; uint8_t cols, rows; uint8_t mines; } MsLevel;
static const MsLevel ms_levels[MS_NLEVELS] = {
    { "Mini",          6,  6,  5 },
    { "Iniciante",     9,  9, 10 },
    { "Intermediario", 16, 16, 40 },
    { "Especialista",  30, 16, 99 },
};
static int ms_level_idx = 1;                         // comeca no Iniciante (o de sempre)
static int ms_cols = 9, ms_rows = 9, ms_mines = 10;  // medidas do nivel atual

// ---- RNG simples ----
static uint32_t ms_seed;
static uint32_t ms_rand(void) {
    ms_seed = ms_seed * 1664525u + 1013904223u;
    return ms_seed;
}

void ms_init(void) {
    ms_cols = ms_levels[ms_level_idx].cols;
    ms_rows = ms_levels[ms_level_idx].rows;
    ms_mines = ms_levels[ms_level_idx].mines;
    if (ms_cur_r >= ms_rows) ms_cur_r = ms_rows - 1;
    if (ms_cur_c >= ms_cols) ms_cur_c = ms_cols - 1;
    ms_seed = timer_get_ticks() + 1;
    for (int r=0;r<MS_MAXR;r++) for(int c=0;c<MS_MAXC;c++) {
        ms_cell[r][c] = 0;
        ms_vis [r][c] = MS_HIDDEN;
    }
    ms_game     = MS_PLAYING;
    ms_flags    = 0;
    ms_revealed = 0;
    ms_first    = 1;
    ms_t0       = 0;
    ms_lost_r   = -1;
    ms_lost_c   = -1;
    ms_all      = 1;
}

// ---- Coloca minas evitando (er,ec) ----
static void ms_place_mines(int er, int ec) {
    int placed = 0;
    while (placed < ms_mines) {
        // bits altos: nos baixos o gerador congruencial tem periodo curtissimo (em campo pequeno nunca fechava as minas)
        int r = (int)((ms_rand() >> 16) % ms_rows);
        int c = (int)((ms_rand() >> 16) % ms_cols);
        if (ms_cell[r][c] & 0x80) continue;
        if (r==er && c==ec)       continue;
        ms_cell[r][c] |= 0x80;
        placed++;
    }
    // Calcula contagens
    for (int r=0;r<ms_rows;r++) for(int c=0;c<ms_cols;c++) {
        if (ms_cell[r][c] & 0x80) continue;
        int cnt = 0;
        for (int dr=-1;dr<=1;dr++) for(int dc=-1;dc<=1;dc++) {
            int nr=r+dr, nc=c+dc;
            if (nr<0||nr>=ms_rows||nc<0||nc>=ms_cols) continue;
            if (ms_cell[nr][nc] & 0x80) cnt++;
        }
        ms_cell[r][c] = (uint8_t)cnt;
    }
}

// ---- Reveal flood-fill iterativo ----
static void ms_reveal(int sr, int sc) {
    // Stack simples
    int8_t stk_r[MS_MAXR*MS_MAXC], stk_c[MS_MAXR*MS_MAXC];
    int top = 0;
    stk_r[top] = (int8_t)sr; stk_c[top] = (int8_t)sc; top++;

    while (top > 0) {
        top--;
        int r = stk_r[top], c = stk_c[top];
        if (r<0||r>=ms_rows||c<0||c>=ms_cols) continue;
        if (ms_vis[r][c] == MS_REVEALED) continue;
        if (ms_vis[r][c] == MS_FLAGGED)  continue;
        ms_vis[r][c] = MS_REVEALED;
        ms_revealed++;
        if ((ms_cell[r][c] & 0x7F) == 0 && !(ms_cell[r][c] & 0x80)) {
            for (int dr=-1;dr<=1;dr++) for(int dc=-1;dc<=1;dc++) {
                if (dr==0&&dc==0) continue;
                int nr=r+dr,nc=c+dc;
                if (nr>=0&&nr<ms_rows&&nc>=0&&nc<ms_cols)
                    if (ms_vis[nr][nc]==MS_HIDDEN && top<ms_rows*ms_cols-1) {
                        stk_r[top]=(int8_t)nr; stk_c[top]=(int8_t)nc; top++;
                    }
            }
        }
    }
}

// ---- Desenho de células ----
#define HEADER_H 28

static void draw_cell(int cx, int cy, int r, int c) {
    uint8_t vis  = ms_vis[r][c];
    uint8_t cell = ms_cell[r][c];
    int x = cx + c * MS_CELL;
    int y = cy + r * MS_CELL;

    if (vis == MS_HIDDEN || vis == MS_FLAGGED) {
        // Célula coberta: efeito 3D
        vga12h_rect  (x, y, MS_CELL, MS_CELL, 7);
        vga12h_hline (x+1, y+1, MS_CELL-2, 15);  // branco topo
        vga12h_vline (x+1, y+1, MS_CELL-2, 15);  // branco esquerda
        vga12h_hline (x+1, y+MS_CELL-1, MS_CELL-1, 8); // cinza escuro baixo
        vga12h_vline (x+MS_CELL-1, y+1, MS_CELL-1, 8); // cinza escuro direita

        if (vis == MS_FLAGGED) {
            // Bandeira: haste vertical + triângulo vermelho
            vga12h_vline(x+7, y+4, 9, 0);
            vga12h_rect (x+4, y+4, 5, 3, 4);   // vermelho
            vga12h_rect (x+4, y+7, 5, 1, 0);   // pé
            vga12h_hline(x+4, y+12, 8, 0);     // base
        }
    } else {
        // Célula revelada
        vga12h_rect(x, y, MS_CELL, MS_CELL, ms_game==MS_LOST && (ms_cell[r][c]&0x80) ? 4 : 7);
        vga12h_border(x, y, MS_CELL, MS_CELL, 8);

        if (cell & 0x80) {
            // Mina: círculo preto com espinhos
            vga12h_rect (x+5, y+4, 6, 8, 0);
            vga12h_rect (x+4, y+5, 8, 6, 0);
            // Espinhos
            vga12h_pixel(x+5, y+3, 0); vga12h_pixel(x+10, y+3, 0);
            vga12h_pixel(x+3, y+5, 0); vga12h_pixel(x+12, y+5, 0);
            vga12h_pixel(x+3, y+10, 0); vga12h_pixel(x+12, y+10, 0);
            vga12h_pixel(x+5, y+12, 0); vga12h_pixel(x+10, y+12, 0);
            vga12h_pixel(x+8, y+6, 15); // brilho
        } else {
            int n = cell & 0x7F;
            if (n > 0) {
                char s[2] = { (char)('0' + n), 0 };
                vga12h_string(x+4, y+4, s, num_col[n], 7);
            }
        }
    }

    // Cursor do teclado: moldura azul por dentro da celula
    if (ms_cur_on && r == ms_cur_r && c == ms_cur_c) {
        vga12h_border(x + 1, y + 1, MS_CELL - 2, MS_CELL - 2, 1);
        vga12h_border(x + 2, y + 2, MS_CELL - 4, MS_CELL - 4, 1);
    }

    // Célula da derrota: fundo vermelho brilhante
    if (ms_game == MS_LOST && r==ms_lost_r && c==ms_lost_c) {
        vga12h_rect(x+1, y+1, MS_CELL-2, MS_CELL-2, 12);
        vga12h_rect (x+5, y+4, 6, 8, 0);
        vga12h_rect (x+4, y+5, 8, 6, 0);
    }
}

// Minas que faltam e segundos de jogo (o cabecalho e a chave dele usam os dois)
static int ms_left(void) { int l = ms_mines - ms_flags; return l < 0 ? 0 : l; }
static uint32_t ms_elapsed(void) {
    uint32_t e = (ms_game == MS_PLAYING && !ms_first) ? (timer_get_ticks() - ms_t0) / 1000 : 0;
    return e > 999 ? 999 : e;
}

// ---- Cabeçalho: contador de minas, smile, tempo ----
static void draw_header(int x, int y, int w) {
    vga12h_rect(x, y, w, HEADER_H, 7);
    vga12h_border(x, y, w, HEADER_H, 8);

    // Contador de minas (esquerda)
    int left = ms_left();
    char cbuf[4];
    cbuf[0] = (char)('0' + (left/100)%10);
    cbuf[1] = (char)('0' + (left/10)%10);
    cbuf[2] = (char)('0' + left%10);
    cbuf[3] = 0;
    vga12h_rect(x+4, y+4, 26, 20, 0);
    vga12h_string(x+6, y+8, cbuf, 4, 0);  // vermelho sobre preto

    // Botão de nível: mostra o número do nível (1 a 4); clicar passa para o próximo
    vga12h_rect  (x+34, y+4, 24, 20, 7);
    vga12h_hline (x+34, y+4, 24, 15);  vga12h_vline (x+34, y+4, 20, 15);
    vga12h_hline (x+34, y+23, 24, 8);  vga12h_vline (x+57, y+4, 20, 8);
    {
        char nb[2] = { (char)('1' + ms_level_idx), 0 };
        vga12h_string(x+42, y+8, nb, 1, 7);
    }

    // Botão smile (centro)
    int sx = x + w/2 - 10;
    int sy = y + 4;
    vga12h_rect  (sx, sy, 20, 20, 14);   // amarelo
    vga12h_border(sx, sy, 20, 20, 8);
    if (ms_game == MS_PLAYING || ms_game == MS_IDLE) {
        // Olhos
        vga12h_pixel(sx+6,  sy+7, 0);
        vga12h_pixel(sx+13, sy+7, 0);
        // Sorriso
        vga12h_hline(sx+5, sy+13, 10, 0);
        vga12h_pixel(sx+4,  sy+12, 0);
        vga12h_pixel(sx+15, sy+12, 0);
    } else if (ms_game == MS_LOST) {
        // X nos olhos
        vga12h_pixel(sx+5,  sy+6, 0); vga12h_pixel(sx+7,  sy+8, 0);
        vga12h_pixel(sx+7,  sy+6, 0); vga12h_pixel(sx+5,  sy+8, 0);
        vga12h_pixel(sx+12, sy+6, 0); vga12h_pixel(sx+14, sy+8, 0);
        vga12h_pixel(sx+14, sy+6, 0); vga12h_pixel(sx+12, sy+8, 0);
        // Boca triste
        vga12h_hline(sx+5, sy+14, 10, 0);
        vga12h_pixel(sx+4, sy+15, 0);
        vga12h_pixel(sx+15,sy+15, 0);
    } else {
        // Óculos (vitória)
        vga12h_border(sx+4,  sy+6, 5, 5, 0);
        vga12h_border(sx+11, sy+6, 5, 5, 0);
        vga12h_hline(sx+5, sy+12, 10, 0);
        vga12h_pixel(sx+4, sy+11, 0);
        vga12h_pixel(sx+15,sy+11, 0);
    }

    // Timer (direita)
    uint32_t elapsed = ms_elapsed();
    char tbuf[4];
    tbuf[0] = (char)('0' + (elapsed/100)%10);
    tbuf[1] = (char)('0' + (elapsed/10)%10);
    tbuf[2] = (char)('0' + elapsed%10);
    tbuf[3] = 0;
    vga12h_rect(x+w-30, y+4, 26, 20, 0);
    vga12h_string(x+w-28, y+8, tbuf, 4, 0);
}

// O que muda o desenho de uma celula durante o jogo: coberta / aberta / bandeira e o cursor do teclado
// (o numero e a mina so mudam num jogo novo, que repinta tudo)
static uint8_t cell_key(int r, int c) {
    return ms_vis[r][c] | (ms_cur_on && r == ms_cur_r && c == ms_cur_c) << 2;
}

// Mesmo para o cabecalho: minas que faltam, nivel, carinha e segundos
static uint32_t hdr_key(void) {
    return (uint32_t)ms_left() | (uint32_t)ms_level_idx << 7 | (uint32_t)ms_game << 9 | ms_elapsed() << 11;
}

// ---- API pública ----
// Pinta o que difere do que esta na tela (all = 1: tudo, como depois de pintar o fundo)
static __attribute__((noinline)) void ms_sync(int x, int y, int w, int all) {
    uint32_t hk = hdr_key();
    if (all || hk != ms_hdr_shown) { draw_header(x+4, y+2, w-8); ms_hdr_shown = hk; }
    int gx = x + (w - ms_cols*MS_CELL) / 2, gy = y + HEADER_H + 4;
    for (int r=0;r<ms_rows;r++)
        for (int c=0;c<ms_cols;c++) {
            uint8_t k = cell_key(r, c);
            if (!all && k == ms_shown[r][c]) continue;
            draw_cell(gx, gy, r, c);
            ms_shown[r][c] = k;
        }
}

static void ms_paint(int x, int y, int w, int clear) {
    if (clear) vga12h_rect(x, y, w, ms_rows*MS_CELL + HEADER_H + 8, 7);
    vga12h_border(x + (w - ms_cols*MS_CELL) / 2 - 1, y + HEADER_H + 3, ms_cols*MS_CELL+2, ms_rows*MS_CELL+2, 8);
    ms_sync(x, y, w, 1);
    ms_all = 0;
}

// Pinta so o que mudou: celulas diferentes do que esta na tela e o cabecalho (minas, carinha, tempo)
void ms_flush(int x, int y, int w, int h) {
    (void)h;
    ms_sync(x, y, w, ms_all);                    // jogo novo: o fundo e a moldura ja estao la
    ms_all = 0;
}

// Tem algo novo pra pintar? (o relogio anda sozinho)
int ms_pending(void) { return ms_all || hdr_key() != ms_hdr_shown; }

// Pinta o fundo cinza e o jogo (uso direto)
void ms_draw(int x, int y, int w, int h) {
    (void)h;
    ms_paint(x, y, w, 1);
}

// Pra quando a janela ja foi pintada com o cinza (7) de fundo: so o jogo, sem pintar duas vezes
void ms_draw_on_bg(int x, int y, int w, int h) {
    (void)h;
    ms_paint(x, y, w, 0);
}

// Acao numa celula: clique esquerdo revela, direito poe/tira a bandeira (usado pelo mouse e pelo teclado)
static void ms_cell_action(int r, int c, int right) {
    if (ms_game == MS_WON || ms_game == MS_LOST) return;

    if (right) {
        if (ms_vis[r][c] == MS_HIDDEN) {
            ms_vis[r][c] = MS_FLAGGED;
            ms_flags++;
        } else if (ms_vis[r][c] == MS_FLAGGED) {
            ms_vis[r][c] = MS_HIDDEN;
            ms_flags--;
        }
        return;
    }

    // Revelar
    if (ms_vis[r][c] == MS_FLAGGED || ms_vis[r][c] == MS_REVEALED)
        return;

    if (ms_first) {
        ms_place_mines(r, c);
        ms_first = 0;
        ms_t0 = timer_get_ticks();
    }

    if (ms_cell[r][c] & 0x80) {
        ms_lost_r = r; ms_lost_c = c;
        ms_game = MS_LOST;
        for (int i = 0; i < ms_rows; i++)
            for (int j = 0; j < ms_cols; j++)
                if ((ms_cell[i][j] & 0x80) && ms_vis[i][j] != MS_FLAGGED)
                    ms_vis[i][j] = MS_REVEALED;
        return;
    }

    ms_reveal(r, c);

    if (ms_revealed == ms_rows * ms_cols - ms_mines)
        ms_game = MS_WON;
}

void ms_click(int sx, int sy, int cx, int cy, int cw, int ch, int right) {
    (void)ch; // altura da área não usada, mas mantida por compatibilidade

    int grid_w = ms_cols * MS_CELL;
    int grid_h = ms_rows * MS_CELL;
    int gx = cx + (cw - grid_w) / 2;
    int gy = cy + HEADER_H + 4;

    // Verifica se o clique está dentro da grade
    if (sx < gx || sx >= gx + grid_w || sy < gy || sy >= gy + grid_h)
        return;

    int c = (sx - gx) / MS_CELL;
    int r = (sy - gy) / MS_CELL;

    // Clique no smile? (opcional: pode tratar aqui ou deixar para o evento de janela)
    // Por simplicidade, melhor ignorar smile por enquanto, pois já há tratamento no balloon?

    ms_cur_on = 0;                       // usou o mouse: o cursor do teclado some
    ms_cell_action(r, c, right);
}

// Teclado: setas movem o cursor, Espaco/Enter revela, F poe ou tira a bandeira, N comeca outro jogo,
// 1 a 4 escolhem o nivel e M passa para o proximo.
// Devolve 1 se a tecla era do jogo (a janela precisa ser repintada), 2 se trocou de nivel
// (a janela tambem muda de tamanho), 0 se nao era com a gente.
int ms_key(int key) {
    if (key >= '1' && key <= '0' + MS_NLEVELS) { ms_set_level(key - '1'); ms_cur_on = 1; return 2; }
    if (key == 'm' || key == 'M')             { ms_set_level(ms_level_idx + 1); ms_cur_on = 1; return 2; }
    int over = (ms_game == MS_WON || ms_game == MS_LOST);
    if (key == 'n' || key == 'N' || (over && (key == ' ' || key == '\n'))) {
        ms_init();
        ms_cur_on = 1;
        return 1;
    }
    int moved = 0;
    if      (key == KEY_UP)    { if (ms_cur_r > 0)           ms_cur_r--; moved = 1; }
    else if (key == KEY_DOWN)  { if (ms_cur_r < ms_rows - 1) ms_cur_r++; moved = 1; }
    else if (key == KEY_LEFT)  { if (ms_cur_c > 0)           ms_cur_c--; moved = 1; }
    else if (key == KEY_RIGHT) { if (ms_cur_c < ms_cols - 1) ms_cur_c++; moved = 1; }
    else if (key == KEY_HOME)  { ms_cur_c = 0;               moved = 1; }
    else if (key == KEY_END)   { ms_cur_c = ms_cols - 1;     moved = 1; }
    if (moved) { ms_cur_on = 1; return 1; }

    if (key == ' ' || key == '\n') {
        ms_cur_on = 1;
        ms_cell_action(ms_cur_r, ms_cur_c, 0);
        return 1;
    }
    if (key == 'f' || key == 'F') {
        ms_cur_on = 1;
        ms_cell_action(ms_cur_r, ms_cur_c, 1);
        return 1;
    }
    return 0;
}

// ---- Niveis (Mini, Iniciante, Intermediario, Especialista) ----
int ms_level(void) { return ms_level_idx; }

const char *ms_level_name(void) { return ms_levels[ms_level_idx].name; }

// Troca de nivel e comeca um jogo novo nele
void ms_set_level(int idx) {
    if (idx < 0) idx = MS_NLEVELS - 1;
    if (idx >= MS_NLEVELS) idx = 0;
    ms_level_idx = idx;
    ms_init();
}

// Tamanho que a janela precisa ter pro nivel atual (largura inteira; altura sem a barra de titulo)
void ms_window_size(int *w, int *h_no_title) {
    int gw = ms_levels[ms_level_idx].cols * MS_CELL + 16;
    *w = gw < MS_WIN_MIN_W ? MS_WIN_MIN_W : gw;
    *h_no_title = ms_levels[ms_level_idx].rows * MS_CELL + HEADER_H + 8 + 10;
}

// O clique caiu no botao de nivel? (cx,cy,cw = area de conteudo da janela, como em ms_click)
int ms_level_hit(int sx, int sy, int cx, int cy) {
    int bx = cx + 4 + 34, by = cy + 2 + 4;
    return sx >= bx && sx < bx + 24 && sy >= by && sy < by + 20;
}
