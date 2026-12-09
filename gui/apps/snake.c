// snake.c -- jogo da cobrinha do Balloon
#include "snake.h"
#include "vga12h.h"
#include "keyboard.h"
#include <stdint.h>

// ---- Estado ----
#define ST_READY   0     // esperando a primeira tecla
#define ST_PLAY    1
#define ST_PAUSED  2
#define ST_OVER    3     // bateu
#define ST_WON     4     // encheu o campo

#define NCELLS (SN_COLS * SN_ROWS)

static uint8_t  body_x[NCELLS], body_y[NCELLS];   // fila circular: tail ... head
static int      head_i, tail_i, len;
static int      dir_x, dir_y;                      // direcao atual
static int      q_x[2], q_y[2], q_n;               // ate 2 viradas na fila (virar rapido duas vezes num passo so)
static int      food_x, food_y;
static int      state;
static int      wrap;                              // 0 = parede mata, 1 = atravessa
static int      speed = 1;                         // 0 lento, 1 normal, 2 rapido
static int      score;
static int      best[2][3];                        // recorde por modo e velocidade
static uint32_t next_step;
static uint32_t seed;
static int      all_dirty = 1;                     // 1 = campo e placar inteiros mudaram (jogo novo)
static int      msg_dirty;                         // 1 = a caixa de mensagem entrou ou saiu

static const uint16_t step_ms[3] = { 170, 115, 75 };

// ---- Celulas que mudaram desde a ultima pintura ----
static int     dirty_n;
static uint8_t dirty_x[8], dirty_y[8];
static int     hdr_dirty;

static void mark(int x, int y) {
    for (int i = 0; i < dirty_n; i++) if (dirty_x[i] == x && dirty_y[i] == y) return;
    if (dirty_n < 8) { dirty_x[dirty_n] = (uint8_t)x; dirty_y[dirty_n] = (uint8_t)y; dirty_n++; }
}

// Estados que mostram caixa de mensagem em cima do campo
static int has_msg(int st) { return st != ST_PLAY; }

// Troca de estado so avisando a pintura se a caixa de mensagem entrou ou saiu
static void set_state(int st) {
    if (st == state) return;
    if (has_msg(st) || has_msg(state)) msg_dirty = 1;
    state = st;
}

// ---- Sorteio (bits altos: os baixos do gerador congruencial repetem rapido) ----
static uint32_t rnd(void) {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 16;
}

// ---- Ocupacao: grade com 0 = vazio, 1 = corpo ----
static uint8_t occ[SN_ROWS][SN_COLS];

static void place_food(void) {
    int free_cells = NCELLS - len;
    if (free_cells <= 0) { set_state(ST_WON); return; }
    int k = (int)(rnd() % (uint32_t)free_cells);       // k-esima celula livre
    for (int y = 0; y < SN_ROWS; y++)
        for (int x = 0; x < SN_COLS; x++) {
            if (occ[y][x]) continue;
            if (k-- == 0) { food_x = x; food_y = y; mark(x, y); return; }
        }
}

void snake_init(void) {
    for (int y = 0; y < SN_ROWS; y++) for (int x = 0; x < SN_COLS; x++) occ[y][x] = 0;
    len = 3;
    int sy = SN_ROWS / 2, sx = SN_COLS / 2 - 2;
    for (int i = 0; i < len; i++) {
        body_x[i] = (uint8_t)(sx + i); body_y[i] = (uint8_t)sy;
        occ[sy][sx + i] = 1;
    }
    tail_i = 0; head_i = len - 1;
    dir_x = 1; dir_y = 0; q_n = 0;
    score = 0;
    set_state(ST_READY);
    dirty_n = 0; hdr_dirty = 0;
    all_dirty = 1;
    place_food();
}

// ---- Um passo do jogo ----
static void step(void) {
    // pega a proxima virada da fila (ja foi validada contra a direcao na hora de entrar)
    if (q_n > 0) { dir_x = q_x[0]; dir_y = q_y[0]; q_x[0] = q_x[1]; q_y[0] = q_y[1]; q_n--; }

    int nx = body_x[head_i] + dir_x, ny = body_y[head_i] + dir_y;
    if (wrap) {
        if (nx < 0) nx = SN_COLS - 1; else if (nx >= SN_COLS) nx = 0;
        if (ny < 0) ny = SN_ROWS - 1; else if (ny >= SN_ROWS) ny = 0;
    } else if (nx < 0 || nx >= SN_COLS || ny < 0 || ny >= SN_ROWS) {
        set_state(ST_OVER); hdr_dirty = 1; return;
    }

    int eat = (nx == food_x && ny == food_y);
    // a ponta do rabo sai do lugar neste passo (a menos que coma), entao pode ser pisada
    int tx = body_x[tail_i], ty = body_y[tail_i];
    if (occ[ny][nx] && !(nx == tx && ny == ty && !eat)) { set_state(ST_OVER); hdr_dirty = 1; return; }

    int ohx = body_x[head_i], ohy = body_y[head_i];
    if (!eat) {
        occ[ty][tx] = 0;
        mark(tx, ty);
        tail_i = (tail_i + 1) % NCELLS;
    } else {
        len++;
    }
    head_i = (head_i + 1) % NCELLS;
    body_x[head_i] = (uint8_t)nx; body_y[head_i] = (uint8_t)ny;
    occ[ny][nx] = 1;
    mark(ohx, ohy);            // a cabeca antiga vira corpo
    mark(nx, ny);

    if (eat) {
        score += 10 * (speed + 1);
        if (score > best[wrap][speed]) best[wrap][speed] = score;
        hdr_dirty = 1;
        place_food();
        if (state == ST_WON) hdr_dirty = 1;
    }
}

// ---- Teclado ----
static void turn(int dx, int dy) {
    // compara com a ultima direcao ja decidida (a da fila, se houver)
    int cx = q_n ? q_x[q_n - 1] : dir_x, cy = q_n ? q_y[q_n - 1] : dir_y;
    if (dx == -cx && dy == -cy) return;            // meia-volta: a cobra bateria nela mesma
    if (state == ST_READY) { set_state(ST_PLAY); next_step = 0; }
    if (dx == cx && dy == cy) return;              // mesma direcao: so serve pra comecar
    if (q_n < 2) { q_x[q_n] = dx; q_y[q_n] = dy; q_n++; }
}

int snake_key(int key) {
    if (key == 'n' || key == 'N' || ((state == ST_OVER || state == ST_WON) && (key == ' ' || key == '\n'))) {
        snake_init();
        return 2;
    }
    if (key == 'm' || key == 'M') { wrap ^= 1; snake_init(); return 2; }
    if (key >= '1' && key <= '3') { speed = key - '1'; snake_init(); return 2; }

    if (key == 'p' || key == 'P' || key == ' ') {
        if (state == ST_PLAY)        { set_state(ST_PAUSED); return 2; }
        if (state == ST_PAUSED)      { set_state(ST_PLAY); next_step = 0; return 2; }
        return 0;                                  // pronto ou fim de jogo: nada muda
    }

    int dx = 0, dy = 0;
    if      (key == KEY_UP    || key == 'w' || key == 'W') dy = -1;
    else if (key == KEY_DOWN  || key == 's' || key == 'S') dy = 1;
    else if (key == KEY_LEFT  || key == 'a' || key == 'A') dx = -1;
    else if (key == KEY_RIGHT || key == 'd' || key == 'D') dx = 1;
    else return 0;

    if (state == ST_PAUSED) { set_state(ST_PLAY); next_step = 0; return 2; }   // virar tira do pause
    if (state == ST_OVER || state == ST_WON) return 0;       // jogo parado: seta nao muda nada
    int st = state;
    turn(dx, dy);
    return st != state ? 2 : 0;                    // so repinta se saiu do "aperte uma seta"
}

// ---- Relogio ----
int snake_pulse(uint32_t now, int focus) {
    if (!focus && state == ST_PLAY) { set_state(ST_PAUSED); return 1; }
    if (state != ST_PLAY) return 0;
    if (next_step == 0) { next_step = now + step_ms[speed]; return 0; }
    if ((int32_t)(now - next_step) < 0) return 0;
    next_step = now + step_ms[speed];

    seed += now;                                   // um pouco de acaso a mais, vindo do tempo
    step();
    if (state != ST_PLAY) return 1;                // acabou: mostra a mensagem (e o placar)
    return 1;
}

// ---- Desenho ----
static int origin_x(int x, int w) { return x + (w - SN_COLS * SN_CELL) / 2; }
static int origin_y(int y)        { return y + SN_HEADER + 4; }

static void draw_cell(int gx, int gy, int cx, int cy) {
    int px = gx + cx * SN_CELL, py = gy + cy * SN_CELL;
    vga12h_rect(px, py, SN_CELL, SN_CELL, 0);          // chao preto

    if (cx == food_x && cy == food_y && state != ST_WON) {
        // maca: bolinha vermelha com brilho e cabinho
        vga12h_rect(px + 3, py + 4, 6, 6, 12);
        vga12h_rect(px + 2, py + 5, 8, 4, 12);
        vga12h_rect(px + 4, py + 5, 2, 2, 15);
        vga12h_vline(px + 6, py + 2, 2, 6);
        return;
    }
    if (!occ[cy][cx]) return;
    int is_head = (cx == body_x[head_i] && cy == body_y[head_i]);
    uint8_t col = is_head ? 10 : 2;
    vga12h_rect(px + 1, py + 1, SN_CELL - 2, SN_CELL - 2, col);
    vga12h_hline(px + 1, py + 1, SN_CELL - 2, is_head ? 15 : 10);
    vga12h_vline(px + 1, py + 1, SN_CELL - 2, is_head ? 15 : 10);
    if (is_head) {                                 // olhos do lado pra onde ela olha
        int ex = dir_x > 0 ? 7 : dir_x < 0 ? 2 : 3, ey = dir_y > 0 ? 7 : dir_y < 0 ? 2 : 3;
        if (dir_x != 0) { vga12h_rect(px + ex, py + 2, 2, 2, 0); vga12h_rect(px + ex, py + 8, 2, 2, 0); }
        else            { vga12h_rect(px + 2, py + ey, 2, 2, 0); vga12h_rect(px + 8, py + ey, 2, 2, 0); }
    }
}

static void num3(char *o, int v) {
    if (v > 9999) v = 9999;
    o[0] = (char)('0' + (v / 1000) % 10); o[1] = (char)('0' + (v / 100) % 10);
    o[2] = (char)('0' + (v / 10) % 10);   o[3] = (char)('0' + v % 10); o[4] = 0;
}

static void draw_header(int x, int y, int w) {
    // dois placares em relevo afundado, e o modo/velocidade do lado
    vga12h_rect(x, y, w, SN_HEADER - 2, 7);
    vga12h_border(x, y, w, SN_HEADER - 2, 8);
    char a[5], b[5];
    num3(a, score); num3(b, best[wrap][speed]);
    vga12h_text_tr(x + 6, y + 2, "Pontos", 0);
    vga12h_rect(x + 6, y + 13, 36, 9, 0);
    vga12h_string(x + 8, y + 14, a, 10, 0);
    vga12h_text_tr(x + 52, y + 2, "Recorde", 0);
    vga12h_rect(x + 52, y + 13, 36, 9, 0);
    vga12h_string(x + 54, y + 14, b, 14, 0);
    static const char *const vn[3] = { "Lento", "Normal", "Rapido" };
    vga12h_text_tr(x + 104, y + 2, wrap ? "Atravessa" : "Paredes", 0);
    vga12h_text_tr(x + 104, y + 12, vn[speed], 1);
}

static void draw_msg(int gx, int gy, const char *l1, const char *l2) {
    int bw = 168, bh = l2 ? 38 : 24;
    int bx = gx + (SN_COLS * SN_CELL - bw) / 2, by = gy + (SN_ROWS * SN_CELL - bh) / 2;
    vga12h_rect(bx, by, bw, bh, 0);
    vga12h_border(bx, by, bw, bh, 15);
    vga12h_text_tr(bx + (bw - vga12h_textpx(l1)) / 2, by + 5, l1, 15);
    if (l2) vga12h_text_tr(bx + (bw - vga12h_textpx(l2)) / 2, by + 20, l2, 7);
}

static void draw_state_msg(int gx, int gy) {
    if      (state == ST_READY)  draw_msg(gx, gy, "Aperte uma seta", "para comecar");
    else if (state == ST_PAUSED) draw_msg(gx, gy, "Pausado", "P ou uma seta continua");
    else if (state == ST_OVER)   draw_msg(gx, gy, "Fim de jogo!", "N ou Espaco: de novo");
    else if (state == ST_WON)    draw_msg(gx, gy, "Voce encheu o campo!", "N ou Espaco: de novo");
}

static void paint(int x, int y, int w, int clear) {
    if (clear) vga12h_rect(x, y, w, SN_ROWS * SN_CELL + SN_HEADER + 12, 7);
    int gx = origin_x(x, w), gy = origin_y(y);
    draw_header(x + (w - SN_COLS * SN_CELL) / 2, y + 2, SN_COLS * SN_CELL);
    vga12h_border(gx - 1, gy - 1, SN_COLS * SN_CELL + 2, SN_ROWS * SN_CELL + 2, 8);
    for (int cy = 0; cy < SN_ROWS; cy++)
        for (int cx = 0; cx < SN_COLS; cx++) draw_cell(gx, gy, cx, cy);
    draw_state_msg(gx, gy);
    dirty_n = 0; hdr_dirty = 0; all_dirty = 0; msg_dirty = 0;
}

void snake_draw(int x, int y, int w, int h)       { (void)h; paint(x, y, w, 1); }
void snake_draw_on_bg(int x, int y, int w, int h) { (void)h; paint(x, y, w, 0); }

void snake_flush(int x, int y, int w, int h) {
    if (all_dirty) { snake_draw_on_bg(x, y, w, h); return; }   // jogo novo: tudo mudou
    int gx = origin_x(x, w), gy = origin_y(y);
    for (int i = 0; i < dirty_n; i++) draw_cell(gx, gy, dirty_x[i], dirty_y[i]);
    if (hdr_dirty) draw_header(x + (w - SN_COLS * SN_CELL) / 2, y + 2, SN_COLS * SN_CELL);
    if (msg_dirty) {                               // a caixa entrou ou saiu: so as celulas debaixo dela
        int bx = (SN_COLS * SN_CELL - 168) / 2, by = (SN_ROWS * SN_CELL - 38) / 2;
        for (int cy = by / SN_CELL; cy <= (by + 37) / SN_CELL; cy++)
            for (int cx = bx / SN_CELL; cx <= (bx + 167) / SN_CELL; cx++) draw_cell(gx, gy, cx, cy);
        draw_state_msg(gx, gy);
    }
    dirty_n = 0; hdr_dirty = 0; msg_dirty = 0;
}

void snake_window_size(int *w, int *h_no_title) {
    *w = SN_COLS * SN_CELL + 16;
    *h_no_title = SN_ROWS * SN_CELL + SN_HEADER + 12;
}
