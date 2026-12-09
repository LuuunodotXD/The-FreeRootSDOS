// balloon.c — interface gráfica Balloon
// Modo: VGA 12h — 640×480, 16 cores
// Funcionalidades: barra de menus com relógio 12h, ícones no desktop, janelas arrastáveis,
//                  terminal gráfico, explorador de arquivos, janela "Sobre"

#include "balloon.h"
#include "vga12h.h"
#include "mouse.h"
#include "keyboard.h"
#include "terminal.h"
#include "shell.h"
#include "idt.h"
#include "fs.h"
#include "fs_disk.h"
#include "vfs.h"
#include "io.h"
#include "sound.h"
#include "rtl8139.h"
#include "net.h"
#include "netdev.h"
#include "dns.h"
#include "arp.h"
#include "bmp.h"
#include "minesweeper.h"
#include "snake.h"
#include "vga_mode.h"
#include "browser.h"
#include "runsilent.h"
#include "ui.h"
#include "fileops.h"
#include "kmalloc.h"
#include "dhcp.h"
#include <stdint.h>
// ----------------------------------------------------------------
// Cores
// ----------------------------------------------------------------
#define C_BLACK   0
#define C_BLUE    1
#define C_GREEN   2
#define C_CYAN    3
#define C_RED     4
#define C_MAGENTA 5
#define C_BROWN   6
#define C_LGRAY   7
#define C_DGRAY   8
#define C_LBLUE   9
#define C_LGREEN 10
#define C_LCYAN  11
#define C_LRED   12
#define C_PINK   13
#define C_YELLOW 14
#define C_WHITE  15

// ----------------------------------------------------------------
// Layout
// ----------------------------------------------------------------
#define MENUBAR_H    14
#define TITLEBAR_H   13
#define CLOSEBOX_SZ  11
#define MINBOX_SZ    11          // ← linha nova
#define MINBOX_OFF   (CLOSEBOX_SZ + 3)   // offset da closebox
#define RESIZE_SZ    8
#define WIN_MIN_W    120
#define WIN_MIN_H    (TITLEBAR_H + 40)
#define MAXBOX_SZ    11
#define MAXBOX_OFF   (MINBOX_OFF + MINBOX_SZ + 3)
#define SHADOW_SZ    3           // espessura da sombra das janelas

// ----------------------------------------------------------------
// Tema: todas as cores da interface em um lugar so
// (a placa tem 16 cores; a ideia e usar poucas e de forma consistente)
// ----------------------------------------------------------------
// As quatro cores do meio podem ser trocadas no painel "Aparencia" (ver theme_* mais abaixo).
static uint8_t th_desktop  = C_CYAN;     // fundo liso da area de trabalho
static uint8_t th_bar      = C_WHITE;    // barra de menus
static uint8_t th_title_on = C_BLUE;     // barra de titulo da janela em foco
static uint8_t th_select   = C_BLUE;     // selecao (icones, itens de menu)
#define TH_DESKTOP    th_desktop
#define TH_BAR        th_bar
#define TH_TITLE_ON   th_title_on
#define TH_TITLE_OFF  C_LGRAY     // barra de titulo das outras janelas
#define TH_SHADOW     C_DGRAY     // sombra das janelas e menus
#define TH_SELECT     th_select

// Area que esta sendo repintada agora (balloon_redraw_rect). Quando a tela toda e
// repintada, e o retangulo inteiro. As funcoes de desenho usam isso pra pular o que
// esta fora, e o vga12h_set_clip garante que nada vaza.
static int rd_x0 = 0, rd_y0 = 0, rd_x1 = VGA12_W, rd_y1 = VGA12_H;

static int rd_hit(int x, int y, int w, int h) {
    return x < rd_x1 && x + w > rd_x0 && y < rd_y1 && y + h > rd_y0;
}

void balloon_redraw_rect(int x, int y, int w, int h);

// 1 enquanto o draw_window esta chamando o draw_fn de uma janela cujo corpo ele ja pintou
// com UI_BG. Ai o conteudo nao precisa pintar o fundo de novo (era tudo pintado duas vezes).
// Fica em 0 fora disso: quem chama um desenho direto (ex.: fx_flush) continua pintando o
// proprio fundo, entao nenhum caminho de repintura parcial perde o fundo.
static int body_ready = 0;

static void body_fill(int x, int y, int w, int h) {
    if (!body_ready) vga12h_rect(x, y, w, h, UI_BG);
}

// Caixa com relevo (estilo botao): raised=1 sai da tela, raised=0 afunda
static void draw_bevel(int x, int y, int w, int h, int raised) {
    uint8_t tl = raised ? C_WHITE : C_DGRAY;
    uint8_t br = raised ? C_DGRAY : C_WHITE;
    vga12h_rect (x, y, w, h, C_LGRAY);
    vga12h_hline(x, y, w, tl);          vga12h_vline(x, y, h, tl);
    vga12h_hline(x, y + h - 1, w, br);  vga12h_vline(x + w - 1, y, h, br);
}

static const struct { int x; const char *label; char mn; } menu_items[] = {
    {   6, "Balloon", 'b' },
    {  94, "File",    'f' },
    { 158, "Edit",    'e' },
    {   0, 0,         0   },
};

// Sublinha a letra de atalho (mn) de um rotulo: a primeira ocorrencia, sem diferenciar maiuscula
static void draw_mnemonic(int x, int y, const char *s, char mn, uint8_t color) {
    char pre[40]; int i = 0;
    for (; s[i] && i < 39; i++) {
        char c = s[i]; if (c >= 'A' && c <= 'Z') c += 32;
        if (c == mn) break;
        pre[i] = s[i];
    }
    if (!s[i] || i >= 39) return;
    pre[i] = 0;
    char one[2] = { s[i], 0 };
    vga12h_hline(x + vga12h_textpx(pre), y + 11, vga12h_textpx(one), color);
}

// ----------------------------------------------------------------
// Dropdown genérico — suporta os 3 menus (Balloon/File/Edit) com o
// mesmo mecanismo de desenho, hit-test e execução, evitando o tipo
// de bug em que a coordenada do hit-test desalinha do texto desenhado.
// ----------------------------------------------------------------
typedef struct { const char *label; int sep_before; char mn; } DDItem;

static const DDItem dd_items_balloon[] = {
    { "Sobre o Balloon",  0, 's' },
    { "Aparencia",        0, 'a' },
    { "Voltar ao Shell",  1, 'v' },
    { "Reiniciar",        0, 'r' },
    { "Desligar",         0, 'd' },
};
static const DDItem dd_items_file[] = {
    { "Novo Terminal",    0, 'n' },
    { "Abrir Explorador", 0, 'x' },
    { "Abrir Editor",     0, 'e' },
    { "Fechar Janela",    1, 'f' },
};
static const DDItem dd_items_edit[] = {
    { "Limpar Terminal",   0, 'l' },
    { "Atualizar Desktop", 1, 'a' },
    { "Papel de Parede",   0, 'p' },
};

#define DD_ROW_H    14
#define DD_SEP_GAP   8
#define DD_PAD_TOP   4
#define DD_PAD_BOT   4
#define DD_TOP       MENUBAR_H

static int dropdown_open = -1;   // -1 = fechado; 0/1/2 = Balloon/File/Edit
static int kb_mode = 0;          // quem recebe o teclado: 0 = janela em foco, 1 = dock, 2 = icones do desktop
static int dd_sel = -1;          // item marcado pelo teclado (-1 = nenhum; o mouse nao marca)

static const DDItem *dd_menu_items(int menu, int *count) {
    switch (menu) {
        case 0: *count = 5; return dd_items_balloon;
        case 1: *count = 4; return dd_items_file;
        case 2: *count = 3; return dd_items_edit;
    }
    *count = 0; return 0;
}

// Calcula geometria (posição/tamanho) do dropdown atualmente aberto.
// Usado tanto pelo desenho quanto pelo hit-test — garante que os dois
// nunca desalinhem entre si.
static int dd_geom(int menu, int *out_x, int *out_w, int *out_h,
                    int *out_n, const DDItem **out_items) {
    int n; const DDItem *items = dd_menu_items(menu, &n);
    if (!items) return 0;
    int maxw = 0;
    for (int i = 0; i < n; i++) {
        int w = vga12h_textpx(items[i].label);
        if (w > maxw) maxw = w;
    }
    int h = DD_PAD_TOP + DD_PAD_BOT;
    for (int i = 0; i < n; i++) {
        if (items[i].sep_before) h += DD_SEP_GAP;
        h += DD_ROW_H;
    }
    *out_x = menu_items[menu].x - 2;
    *out_w = maxw + 16;
    *out_h = h;
    *out_n = n;
    *out_items = items;
    return 1;
}

// ----------------------------------------------------------------
// Janelas
// ----------------------------------------------------------------
typedef struct {
    int         active;
    int         minimized;
    int         maximized;
    int         saved_x, saved_y, saved_w, saved_h;
    int         x, y, w, h;
    int         min_w, min_h;     // menor tamanho ao redimensionar (o conteudo deixa de caber abaixo disso)
    char        title[32];
    BalloonDraw draw_fn;
} Window;

static Window windows[BALLOON_MAX_WINDOWS];
static int    num_windows = 0;

// ----------------------------------------------------------------
// Ícones do desktop
// ----------------------------------------------------------------
#define ICON_IMG_W    48
#define ICON_IMG_H    36
#define ICON_GAP_Y     6
#define ICON_TOTAL_H  (ICON_IMG_H + ICON_GAP_Y + 8)  // 50

#define ICON_START_X  20
#define ICON_START_Y  (MENUBAR_H + 18)
#define ICON_STRIDE   80
#define ICON_COUNT     9
#define ED_MAX_LINES 200
#define ED_LINE_LEN   68
#define ED_LH         16

// Forward declarations de funções usadas por draw_icon
static inline void icon_pos(int i, int *ox, int *oy);
static void draw_window(int i);
static void draw_shadow(int x, int y, int ww, int wh);
static int  bring_to_front(int id);
static int  bring_to_front_ex(int id, int full);
static void icon_open_window(int idx);
static void redraw_icon_area(int di);
static void win_area(int i, int *x, int *y, int *w, int *h);
static void redraw_win_area(int i);

// ----------------------------------------------------------------
// RTC
// ----------------------------------------------------------------
static uint8_t rtc_read(uint8_t reg) {
    outb(0x70, reg);
    return inb(0x71);
}

static uint8_t bcd2bin(uint8_t b) {
    return (uint8_t)(((b >> 4) * 10) + (b & 0x0F));
}

static void rtc_get_time(int *h, int *m, int *s) {
    while (rtc_read(0x0A) & 0x80) {}
    uint8_t sec = rtc_read(0x00);
    uint8_t min = rtc_read(0x02);
    uint8_t hr  = rtc_read(0x04);
    uint8_t sb  = rtc_read(0x0B);
    int is_binary = sb & 0x04;
    int is_24h    = sb & 0x02;
    if (!is_binary) {
        uint8_t pm_bit = hr & 0x80;
        hr  = bcd2bin(hr & 0x7F) | pm_bit;
        min = bcd2bin(min);
        sec = bcd2bin(sec);
    }
    if (!is_24h) {
        int pm = (hr & 0x80) != 0;
        hr &= 0x7F;
        if (hr == 12) hr = 0;
        if (pm)       hr = (uint8_t)(hr + 12);
    }
    *h = hr; *m = min; *s = sec;
}

static void fmt_time_12h(int h, int m, int s, char *buf) {
    int h12     = h % 12;
    if (h12 == 0) h12 = 12;
    const char *ap = (h >= 12) ? "PM" : "AM";
    buf[0]  = (h12 >= 10) ? '1' : ' ';
    buf[1]  = '0' + (h12 % 10);
    buf[2]  = ':';
    buf[3]  = '0' + m / 10;
    buf[4]  = '0' + m % 10;
    buf[5]  = ':';
    buf[6]  = '0' + s / 10;
    buf[7]  = '0' + s % 10;
    buf[8]  = ' ';
    buf[9]  = ap[0];
    buf[10] = ap[1];
    buf[11] = '\0';
}

// Cursor do mouse: seta classica, desenhada pixel a pixel (sem ampliar), com contorno
// preto de 1 pixel e miolo branco. Funciona em fundo claro e escuro.
// Para ver o desenho, e so olhar o mapa abaixo: '#' = preto, '.' = branco, ' ' = transparente.
// A ponta da seta (o "hotspot") fica no canto de cima, a esquerda, em (0,0).
#define CUR_LOG_W  12
#define CUR_LOG_H  19
#define CUR_SCALE   1          // 1 = tamanho normal; 2 = o dobro (fica bem mais "quadrado")
#define CUR_W  (CUR_LOG_W * CUR_SCALE)
#define CUR_H  (CUR_LOG_H * CUR_SCALE)

static const char *const cur_map[CUR_LOG_H] = {
    "#           ",
    "##          ",
    "#.#         ",
    "#..#        ",
    "#...#       ",
    "#....#      ",
    "#.....#     ",
    "#......#    ",
    "#.......#   ",
    "#........#  ",
    "#.........# ",
    "#......#####",
    "#...#..#    ",
    "#..# #..#   ",
    "#.#  #..#   ",
    "##    #..#  ",
    "#     #..#  ",
    "       #..# ",
    "       ###  ",
};

#if CUR_SCALE != 1
#error "O cursor novo (vga12h_stamp) so desenha em tamanho normal: use CUR_SCALE 1"
#endif

// Mapas de bits do cursor (bit 15 = coluna da esquerda), montados uma vez a partir do desenho
// acima: um para o contorno preto e outro para o miolo branco.
static uint16_t cur_k[CUR_LOG_H], cur_w[CUR_LOG_H];
static int      cur_bits_ok = 0;
static int      cur_sx = -1, cur_sy = -1;

static void cursor_bits_init(void) {
    for (int r = 0; r < CUR_LOG_H; r++) {
        cur_k[r] = cur_w[r] = 0;
        for (int c = 0; c < CUR_LOG_W; c++) {
            if (cur_map[r][c] == '#')      cur_k[r] |= (uint16_t)(0x8000u >> c);
            else if (cur_map[r][c] == '.') cur_w[r] |= (uint16_t)(0x8000u >> c);
        }
    }
    cur_bits_ok = 1;
}

// O fundo fica guardado na memoria de video fora da tela (vga12h_vsave): copiar pelo latch
// leva 1 leitura + 1 escrita por byte nos 4 planos, bem menos que passar pela RAM.
static void cursor_erase(void) {
    if (cur_sx < 0) return;
    vga12h_vrestore();
    cur_sx = cur_sy = -1;
}

static void cursor_draw(int x, int y) {
    if (!cur_bits_ok) cursor_bits_init();
    vga12h_vsave(x, y, CUR_W, CUR_H);              // guarda o que tinha embaixo
    cur_sx = x; cur_sy = y;
    vga12h_stamp(x, y, CUR_W, CUR_H, cur_k, C_BLACK, cur_w, C_WHITE);
}

// ----------------------------------------------------------------
// Conteúdo das janelas (declarações antecipadas)
// ----------------------------------------------------------------
static void draw_about_content  (int x, int y, int w, int h);
static void draw_panel_content  (int x, int y, int w, int h);
static uint8_t title_highlight(uint8_t c);
static void draw_gterm_content  (int x, int y, int w, int h);
static void draw_win_files      (int x, int y, int w, int h);
static void draw_net_content    (int x, int y, int w, int h);

static void draw_editor_content (int x, int y, int w, int h);
static void draw_minesweeper(int x, int y, int w, int h) {
    if (body_ready) ms_draw_on_bg(x, y, w, h);      // o draw_window ja pintou o cinza de fundo
    else            ms_draw(x, y, w, h);
}

static void draw_snake(int x, int y, int w, int h) {
    if (body_ready) snake_draw_on_bg(x, y, w, h);   // o draw_window ja pintou o cinza de fundo
    else            snake_draw(x, y, w, h);
}

static void draw_browser_win(int x, int y, int w, int h) {
    if (body_ready) browser_draw_on_bg(x, y, w, h);
    else            browser_draw(x, y, w, h);
}

typedef struct {
    const char *label;
    const char *win_title;
    int         win_w, win_h;
    BalloonDraw draw_content;
} IconDef;

// Tamanho do painel "Aparencia" (area util)
#define PN_W   352
#define PN_H   246             // os botoes (PN_BTN_Y + UI_BTN_H) terminam em 236; sobra margem embaixo

static const IconDef icon_defs[ICON_COUNT] = {
    { "Terminal", "Terminal",        610, 306, draw_gterm_content   },
    { "Arquivos", "Arquivos",        500, 300, draw_win_files       },
    { "Rede",     "Painel de Rede",  320, 316, draw_net_content     },
    { "Browser",  "Browser",         580, 340, draw_browser_win },
    { "Minas",    "Campo Minado - Iniciante", MS_COLS*MS_CELL+16, MS_ROWS*MS_CELL+HEADER_H+8+TITLEBAR_H+10, draw_minesweeper },
    { "Editor",   "Editor de Texto", 560, 340, draw_editor_content  },
    { "Sobre",    "Sobre o Balloon", 340, 150, draw_about_content   },   // 340: "FreeRootSD/OS v0.8 Pulsar" nao cabe em 320
    { "Cobra",    "Cobrinha",        SN_COLS*SN_CELL+16, SN_ROWS*SN_CELL+SN_HEADER+8+TITLEBAR_H+10, draw_snake },
    { "Visual",   "Aparencia",       PN_W, PN_H + TITLEBAR_H, draw_panel_content },
};

// ----------------------------------------------------------------
// Ícones do desktop — grade móvel + atalhos customizados
//
// Substitui o layout fixo sequencial por uma grade real (colunas x
// linhas), onde cada ícone (built-in ou atalho pra .bin/.cha) pode
// ser arrastado pra outro quadrado, excluído, ou criado via menu de
// contexto. O layout persiste em A:.VAR/desktop.cfg.
// ----------------------------------------------------------------
#define DESKTOP_MAX_ICONS  32
#define ICON_KIND_BUILTIN   0
#define ICON_KIND_SHORTCUT  1

#define GRID_COLS  (((VGA12_W - ICON_START_X - ICON_IMG_W) / ICON_STRIDE) + 1)
#define GRID_ROWS  (((VGA12_H - ICON_START_Y - 40 - ICON_TOTAL_H) / ICON_TOTAL_H) + 1)  // -40: espaço p/ dock

typedef struct {
    int   used;
    int   kind;          // ICON_KIND_BUILTIN ou ICON_KIND_SHORTCUT
    int   builtin_idx;   // valido se kind==BUILTIN (indice em icon_defs[])
    char  path[48];        // valido se kind==SHORTCUT: caminho do VFS, ex. "C:/jogos/foo.bin"
    char  label[16];       // texto embaixo do icone
    int   col, row;        // posicao na grade
} DesktopIcon;

static DesktopIcon dicons[DESKTOP_MAX_ICONS];

// Primeira letra da extensao do ultimo pedaco de um caminho ('\0' se nao tem)
static char path_ext0(const char *p) {
    int dot = -1;
    for (int i = 0; p[i]; i++) {
        if (p[i] == '.') dot = i;
        if (p[i] == '/' || p[i] == ':') dot = -1;
    }
    return dot >= 0 ? p[dot + 1] : 0;
}

// Rotulo do atalho: nome do arquivo sem pasta e sem extensao (ate 15 letras)
static void path_label(const char *p, char *out) {
    int st = 0;
    for (int i = 0; p[i]; i++) if (p[i] == '/' || p[i] == ':') st = i + 1;
    int n = 0;
    for (int i = st; p[i] && p[i] != '.' && n < 15; i++) out[n++] = p[i];
    out[n] = 0;
}

static void desktop_icons_save(void);   // forward decl

// Retorna 1 se (col,row) ja esta ocupado por outro icone (exceto 'skip')
static int grid_cell_occupied(int col, int row, int skip) {
    for (int i = 0; i < DESKTOP_MAX_ICONS; i++) {
        if (i == skip || !dicons[i].used) continue;
        if (dicons[i].col == col && dicons[i].row == row) return 1;
    }
    return 0;
}

// Acha a primeira celula livre (varredura coluna a coluna, linha a linha)
static int grid_find_free(int *out_col, int *out_row) {
    for (int r = 0; r < GRID_ROWS; r++)
        for (int c = 0; c < GRID_COLS; c++)
            if (!grid_cell_occupied(c, r, -1)) { *out_col = c; *out_row = r; return 1; }
    return 0;
}

static int dicon_find_free_slot(void) {
    for (int i = 0; i < DESKTOP_MAX_ICONS; i++) if (!dicons[i].used) return i;
    return -1;
}

// Retorna 1 se o programa built-in bidx já tem um ícone no desktop
static int builtin_on_desktop(int bidx) {
    for (int i = 0; i < DESKTOP_MAX_ICONS; i++)
        if (dicons[i].used && dicons[i].kind == ICON_KIND_BUILTIN &&
            dicons[i].builtin_idx == bidx)
            return 1;
    return 0;
}

static void dicon_pixel_pos(const DesktopIcon *d, int *ox, int *oy) {
    *ox = ICON_START_X + d->col * ICON_STRIDE;
    *oy = ICON_START_Y  + d->row * ICON_TOTAL_H;
}

static void grid_cell_pixel_pos(int col, int row, int *ox, int *oy) {
    *ox = ICON_START_X + col * ICON_STRIDE;
    *oy = ICON_START_Y  + row * ICON_TOTAL_H;
}

// ----------------------------------------------------------------
// Persistência — A:.VAR/desktop.cfg (texto, uma entrada por linha)
//   B <builtin_idx> <col> <row>
//   P <caminho> <col> <row> <label...>          (atalho; caminho do VFS, sem espacos)
//   S <name> <ext> <drive> <col> <row> <label...>   (formato antigo, ainda lido: 'A' virou C:)
// ----------------------------------------------------------------
static void desktop_seed_defaults(void) {
    for (int i = 0; i < DESKTOP_MAX_ICONS; i++) dicons[i].used = 0;
    for (int i = 0; i < ICON_COUNT; i++) {
        dicons[i].used        = 1;
        dicons[i].kind        = ICON_KIND_BUILTIN;
        dicons[i].builtin_idx = i;
        dicons[i].col         = i % GRID_COLS;
        dicons[i].row         = i / GRID_COLS;
        int li = 0;
        const char *lbl = icon_defs[i].label;
        for (; lbl[li] && li < 15; li++) dicons[i].label[li] = lbl[li];
        dicons[i].label[li] = 0;
    }
}

static int dcfg_int(const char **p) {
    while (**p == ' ') (*p)++;
    int neg = 0;
    if (**p == '-') { neg = 1; (*p)++; }
    int v = 0;
    while (**p >= '0' && **p <= '9') { v = v*10 + (**p - '0'); (*p)++; }
    return neg ? -v : v;
}
static void dcfg_word(const char **p, char *out, int maxlen) {
    while (**p == ' ') (*p)++;
    int i = 0;
    while (**p && **p != ' ' && **p != '\n' && i < maxlen - 1) { out[i++] = **p; (*p)++; }
    out[i] = 0;
}

static void desktop_icons_load(void) {
    const char *src = fsd_read(".desktop", "cfg");
    if (!src) { desktop_seed_defaults(); desktop_icons_save(); return; }

    for (int i = 0; i < DESKTOP_MAX_ICONS; i++) dicons[i].used = 0;

    const char *p = src;
    int slot = 0;
    while (*p && slot < DESKTOP_MAX_ICONS) {
        while (*p == ' ' || *p == '\n') p++;
        if (!*p) break;
        char kind = *p++;

        if (kind == 'B') {
            int bidx = dcfg_int(&p);
            int col  = dcfg_int(&p);
            int row  = dcfg_int(&p);
            if (bidx >= 0 && bidx < ICON_COUNT) {
                dicons[slot].used        = 1;
                dicons[slot].kind        = ICON_KIND_BUILTIN;
                dicons[slot].builtin_idx = bidx;
                dicons[slot].col = col; dicons[slot].row = row;
                int li = 0; const char *lbl = icon_defs[bidx].label;
                for (; lbl[li] && li < 15; li++) dicons[slot].label[li] = lbl[li];
                dicons[slot].label[li] = 0;
                slot++;
            }
        } else if (kind == 'P') {
            char pth[48];
            dcfg_word(&p, pth, sizeof pth);
            int col = dcfg_int(&p);
            int row = dcfg_int(&p);
            while (*p == ' ') p++;
            char label[16]; int li = 0;
            while (*p && *p != '\n' && li < 15) label[li++] = *p++;
            label[li] = 0;
            dicons[slot].used = 1;
            dicons[slot].kind = ICON_KIND_SHORTCUT;
            int i = 0; for (; pth[i]; i++) dicons[slot].path[i] = pth[i]; dicons[slot].path[i] = 0;
            dicons[slot].col = col; dicons[slot].row = row;
            if (li == 0) path_label(pth, dicons[slot].label);
            else { for (i = 0; label[i]; i++) dicons[slot].label[i] = label[i]; dicons[slot].label[i] = 0; }
            slot++;
        } else if (kind == 'S') {
            char name[9], ext[4], drv[2];
            dcfg_word(&p, name, 9);
            dcfg_word(&p, ext, 4);
            dcfg_word(&p, drv, 2);
            int col = dcfg_int(&p);
            int row = dcfg_int(&p);
            while (*p == ' ') p++;
            char label[16]; int li = 0;
            while (*p && *p != '\n' && li < 15) label[li++] = *p++;
            label[li] = 0;

            dicons[slot].used  = 1;
            dicons[slot].kind  = ICON_KIND_SHORTCUT;
            {   // antigo "A" (disco do sistema) agora e o C:; os arquivos ficavam na raiz
                int q = 0; char dl = (drv[0] == 'H' || drv[0] == 'h') ? 'H' : 'C';
                dicons[slot].path[q++] = dl; dicons[slot].path[q++] = ':'; dicons[slot].path[q++] = '/';
                for (int k = 0; name[k] && q < 40; k++) dicons[slot].path[q++] = name[k];
                if (ext[0]) { dicons[slot].path[q++] = '.'; for (int k = 0; ext[k] && q < 46; k++) dicons[slot].path[q++] = ext[k]; }
                dicons[slot].path[q] = 0;
            }
            int i;
            dicons[slot].col = col; dicons[slot].row = row;
            if (li == 0) { for(i=0;name[i]&&i<15;i++) dicons[slot].label[i]=name[i]; dicons[slot].label[i]=0; }
            else         { for(i=0;label[i];i++) dicons[slot].label[i]=label[i]; dicons[slot].label[i]=0; }
            slot++;
        }
        while (*p && *p != '\n') p++;
        if (*p == '\n') p++;
    }

    if (slot == 0) { desktop_seed_defaults(); desktop_icons_save(); }
}

static int dcfg_fmt_int(char *out, int v) {
    if (v == 0) { out[0]='0'; return 1; }
    int neg = v < 0; if (neg) v = -v;
    char tmp[12]; int t = 0;
    while (v > 0) { tmp[t++] = (char)('0' + v % 10); v /= 10; }
    int p = 0;
    if (neg) out[p++] = '-';
    for (int k = t-1; k >= 0; k--) out[p++] = tmp[k];
    return p;
}

static void desktop_icons_save(void) {
    static char buf[4096];
    int pos = 0;
    for (int i = 0; i < DESKTOP_MAX_ICONS; i++) {
        if (!dicons[i].used) continue;
        DesktopIcon *d = &dicons[i];
        char line[112]; int lp = 0;
        if (d->kind == ICON_KIND_BUILTIN) {
            line[lp++]='B'; line[lp++]=' ';
            lp += dcfg_fmt_int(line+lp, d->builtin_idx); line[lp++]=' ';
            lp += dcfg_fmt_int(line+lp, d->col);          line[lp++]=' ';
            lp += dcfg_fmt_int(line+lp, d->row);          line[lp++]='\n';
        } else {
            line[lp++]='P'; line[lp++]=' ';
            for (int k=0; d->path[k]; k++) line[lp++]=d->path[k];  line[lp++]=' ';
            lp += dcfg_fmt_int(line+lp, d->col); line[lp++]=' ';
            lp += dcfg_fmt_int(line+lp, d->row); line[lp++]=' ';
            for (int k=0; d->label[k] && lp < 108; k++) line[lp++]=d->label[k];
            line[lp++]='\n';
        }
        if (pos + lp >= (int)sizeof(buf)) break;
        for (int k=0;k<lp;k++) buf[pos++]=line[k];
    }
    buf[pos] = 0;
    fsd_write(".desktop", "cfg", buf, (uint32_t)pos);
}

static int icon_selected    = -1;
static int icon_last_clicked = -1;

// Arrasto de ícone (mouse-down inicia "press"; só vira drag se passar
// de um limiar de movimento — evita confundir clique com arrasto)
#define ICON_DRAG_THRESHOLD 6
static int icon_press_id = -1;    // dicon sob o mouse no momento do press
static int icon_press_mx, icon_press_my;
static int icon_dragging = 0;
static int icon_drag_col, icon_drag_row;

// ----------------------------------------------------------------
// Programas gerais (declarações antecipadas)
// ----------------------------------------------------------------
#define GTERM_COLS  74
#define GT_LINES    80      // linhas guardadas (tela + rolagem pra tras)
#define GT_VIS_MAX  48      // maximo de linhas visiveis ao mesmo tempo
#define GT_LH       16
#define GT_PAD       4
#define GT_PAD_V     3
#define GT_BG        0
#define GT_HIST_MAX 10
#define CTX_MAX_ITEMS    12
#define CTX_ITEM_H      14
#define CTX_ITEM_W     160
#define CTX_BUF_SIZE     VGA12H_SAVE_SIZE(CTX_ITEM_W + 4, CTX_MAX_ITEMS * CTX_ITEM_H + 6)
#define CTX_OPEN_EDITOR  1
#define CTX_DELETE_FILE  2
#define CTX_OPEN_DIR     3
#define CTX_CLOSE_WIN    4
#define CTX_MIN_WIN      5
#define CTX_NEW_FILE     6
#define CTX_REFRESH      7
#define CTX_VIEW_IMAGE   8
#define CTX_NEW_SHORTCUT 9
#define CTX_DELETE_ICON 10
#define CTX_RUN_FILE    11
#define CTX_COPY        12
#define CTX_CUT         13
#define CTX_PASTE       14
#define CTX_PASTE_INTO  15
#define CTX_RENAME      16
#define CTX_NEW_FOLDER  17
#define CTX_DELETE_DIR  18
#define CTX_EXTRACT_DIR 19
#define CTX_EXTRACT_HERE 20
#define CTX_LIST_ARCH   21
// Ações 100..100+ICON_COUNT-1 = "adicionar atalho de programa <builtin_idx>"
// (fora do switch de ctx_execute — ver checagem por faixa antes do switch)
#define CTX_ADD_BUILTIN_BASE 100

typedef struct { char label[32]; int action; } CtxItem;

static int   ctx_open   = 0;
static int   ctx_x, ctx_y, ctx_w, ctx_h;
static CtxItem ctx_items[CTX_MAX_ITEMS];
static int   ctx_nitems = 0;
static int   ctx_hover  = -1;
static int   ctx_fexp_idx = -1;
static int   ctx_win_id   = -1;
static int   ctx_icon_id  = -1;   // dicon clicado com botao direito, -1 se nenhum
static uint8_t ctx_bg_buf[CTX_BUF_SIZE];
static char  gt_hist[GT_HIST_MAX][GTERM_COLS + 1];
static int   gt_hist_count = 0;
static int   gt_hist_head  = 0;
static int   gt_hist_idx   = -1;
static char  gt_saved[GTERM_COLS + 1];   // linha salva antes de navegar
// Tela do terminal: um anel de GT_LINES linhas. Cada celula guarda o caractere (0 = nunca
// escrita) e a cor (fundo<<4 | frente), igual ao modo texto. "Linha absoluta" e um contador
// que so cresce; a linha n mora em gt_ch[n % GT_LINES].
static char    gt_ch[GT_LINES][GTERM_COLS];
static uint8_t gt_cl[GT_LINES][GTERM_COLS];
static int     gt_row, gt_col;                  // onde a proxima saida vai ser escrita
static int     gt_in_row, gt_pcol, gt_in_max;   // linha do prompt, coluna onde a digitacao comeca, limite
static char    gt_in[GTERM_COLS + 1];
static int     gt_in_len;
static int     gt_in_cur;
static int     gt_win_id = -1;
static int     gt_scroll = 0;                   // linhas rolando pra tras (0 = acompanhando o fim)
static int     gt_lo = 1 << 30, gt_hi = -1;     // faixa de linhas que mudou desde o ultimo desenho
static int     gt_drawn_top = -1;               // primeira linha desenhada da ultima vez (-1 = tudo sujo)
static int     gt_cur_drawn = -1;               // linha onde o cursor foi desenhado
static int     gt_busy = 0;                     // 1 enquanto um comando roda (sem cursor de digitacao)
static uint32_t gt_flush_t = 0;
static int   drag_id    = -1;   // ← linha nova
static int   drag_ox    = 0;    // ← linha nova
static int   drag_oy    = 0;    // ← linha nova
static int   resize_id = -1;
static int   resize_ox = 0, resize_oy = 0;
static int   resize_left = 0;  // 1 = arrastando pelo canto esquerdo

// ----------------------------------------------------------------
// Contorno de arrastar/redimensionar (estilo Windows 3.1/95)
//
// Em vez de redesenhar a janela inteira a cada pixel de movimento, move so uma moldura
// "malha" (pontos de um tabuleiro invertidos). A janela real so e redesenhada UMA VEZ,
// quando o botao do mouse e solto.
//
// A moldura e desenhada com XOR (vga12h_xor_frame): desenhar de novo no mesmo lugar apaga,
// entao nao ha mais tiras de fundo para salvar e restaurar a cada movimento. O cursor do mouse
// precisa estar escondido enquanto isso (quem chama ja faz cursor_erase antes e cursor_draw
// depois; no outline_clear isso e feito aqui dentro).
// ----------------------------------------------------------------
#define OUTLINE_THICK  3

static int outline_valid = 0;
static int outline_x, outline_y, outline_w, outline_h;

// Move o contorno para uma nova posicao/tamanho: apaga a moldura antiga e desenha a nova.
static void outline_move_to(int nx, int ny, int nw, int nh) {
    if (outline_valid) vga12h_xor_frame(outline_x, outline_y, outline_w, outline_h, OUTLINE_THICK);
    vga12h_xor_frame(nx, ny, nw, nh, OUTLINE_THICK);
    outline_x = nx; outline_y = ny; outline_w = nw; outline_h = nh;
    outline_valid = 1;
}

// Remove o contorno da tela (o fundo volta ao que era, sem precisar de copia).
static void outline_clear(void) {
    if (!outline_valid) return;
    cursor_erase();                                  // o XOR nao pode pegar o desenho do mouse
    vga12h_xor_frame(outline_x, outline_y, outline_w, outline_h, OUTLINE_THICK);
    outline_valid = 0;
    cursor_draw(mouse_x(), mouse_y());
}

// Posição/tamanho "pendentes" — só são aplicados de verdade em
// windows[] quando o botão do mouse é solto (commit único).
static int pending_x, pending_y, pending_w, pending_h;
static int   br_win_id = -1;
static int   ed_win_id   = -1;
static char  ed_lines[ED_MAX_LINES][ED_LINE_LEN + 1];
static int   ed_nlines;
static int   ed_row, ed_col, ed_scroll;
static int   ed_modified;
static char  ed_path[64];  // caminho do VFS do arquivo aberto (vazio = sem titulo)
static char  ed_newdir[48];// pasta onde um arquivo novo sera salvo (a do Explorador quando abriu)
static int   ed_ask_save;  // mostrando prompt de salvar
static char  ed_ask_buf[12];
static int   ed_ask_len;
static int   ms_win_id = -1;
static int   sn_win_id = -1;
// Buffer de save (~14KB em BSS)
static char  ed_save_buf[ED_MAX_LINES * (ED_LINE_LEN + 2)];


void shell_build_prompt(char *buf, int max);
int  shell_complete(char *buf, int *lenp, int *curp, int maxlen, char *list, int listmax);
static void gterm_hook(char c);
static void gterm_clear(void);
static void gterm_input_clear_and_prompt(void);
static void gterm_open(int win_id);
static void gterm_key(int key);
static void gterm_redraw_only(void);
static void draw_gterm_content(int x, int y, int w, int h);
static int  win_exposed(int id);

static void draw_minesweeper(int x, int y, int w, int h);
// ----------------------------------------------------------------
// Explorador de arquivos (declarações antecipadas)
// ----------------------------------------------------------------
typedef struct {
    int        active;
    char       drive;
    char       path[48];        // pasta aberta dentro da unidade: "" = raiz, senao "/A/B"
    int        err;             // erro da ultima listagem (0 = ok)
    int        entry_count;
    char       names[64][9];
    char       ext[64][4];
    int        is_dir[64];
    int        selected;
    int        scroll;
    char       msg[44];         // aviso na barra de estado ("Copiado", erros...); some ao clicar de novo
} FileExpState;

static FileExpState fexp;
static int fexp_win_id  = -1;

static void fexp_load_entries(void);
static int  fexp_open_dir(int idx);
static void fexp_init_win(void);
static void draw_win_files(int x, int y, int w, int h);

// ----------------------------------------------------------------
// Imagens dos ícones
// ----------------------------------------------------------------
// ----------------------------------------------------------------
// Icones (48x36). Todos seguem a mesma receita da interface: contorno preto de
// 1 pixel, relevo claro em cima/esquerda e escuro embaixo/direita, uma sombrinha
// no canto e poucas cores, sempre as mesmas da paleta. Nada fica fora da caixa
// ICON_IMG_W x ICON_IMG_H (inclusive a sombra), entao o redesenho parcial funciona.
// ----------------------------------------------------------------

// Caixa com contorno preto e relevo (raised=1 saindo da tela, 0 afundada)
static void ic_box(int x, int y, int w, int h, uint8_t fill, int raised) {
    uint8_t tl = raised ? C_WHITE : C_DGRAY;
    uint8_t br = raised ? C_DGRAY : C_WHITE;
    vga12h_rect (x, y, w, h, C_BLACK);
    vga12h_rect (x + 1, y + 1, w - 2, h - 2, fill);
    vga12h_hline(x + 1, y + 1, w - 2, tl);          vga12h_vline(x + 1, y + 1, h - 2, tl);
    vga12h_hline(x + 1, y + h - 2, w - 2, br);      vga12h_vline(x + w - 2, y + 1, h - 2, br);
}

// Sombra projetada para baixo e para a direita (desenhe ANTES do corpo)
static void ic_shadow(int x, int y, int w, int h) {
    vga12h_rect(x + 2, y + h, w, 2, TH_SHADOW);
    vga12h_rect(x + w, y + 2, 2, h, TH_SHADOW);
}

// Disco cheio (a largura de cada linha sai de contas inteiras, sem sqrt)
static void ic_disc(int cx, int cy, int r, uint8_t c) {
    for (int dy = -r; dy <= r; dy++) {
        int hw = 0;
        while ((hw + 1) * (hw + 1) + dy * dy <= r * r + r) hw++;
        vga12h_hline(cx - hw, cy + dy, hw * 2 + 1, c);
    }
}

// Terminal: monitor com a tela preta e o prompt verde
static void draw_icon_img_terminal(int x, int y) {
    ic_shadow(x + 2, y + 1, 40, 27);
    ic_box(x + 2, y + 1, 40, 27, C_LGRAY, 1);
    ic_box(x + 5, y + 4, 34, 21, C_BLACK, 0);
    vga12h_string(x + 8, y + 9, ">", C_LGREEN, C_BLACK);
    vga12h_rect  (x + 17, y + 17, 8, 2, C_LGREEN);           // cursor
    vga12h_rect  (x + 31, y + 22, 3, 1, C_DGRAY);            // luzinha do canto da tela
    vga12h_rect  (x + 18, y + 28, 10, 3, C_DGRAY);           // pescoco
    ic_box(x + 11, y + 31, 24, 4, C_LGRAY, 1);               // base
}

// Arquivos: pasta amarela com uma folha aparecendo
static void draw_icon_img_files(int x, int y) {
    ic_shadow(x + 3, y + 8, 40, 25);
    // aba traseira
    vga12h_rect  (x + 3, y + 4, 17, 6, C_BLACK);
    vga12h_rect  (x + 4, y + 5, 15, 5, C_BROWN);
    // folha dentro da pasta
    vga12h_rect  (x + 8, y + 5, 28, 8, C_BLACK);
    vga12h_rect  (x + 9, y + 6, 26, 7, C_WHITE);
    vga12h_hline (x + 11, y + 8, 16, C_LGRAY);
    // frente da pasta
    vga12h_rect  (x + 3, y + 10, 40, 23, C_BLACK);
    vga12h_rect  (x + 4, y + 11, 38, 21, C_YELLOW);
    vga12h_hline (x + 4, y + 11, 38, C_WHITE);               // brilho do topo
    vga12h_vline (x + 4, y + 11, 21, C_WHITE);
    vga12h_hline (x + 4, y + 31, 38, C_BROWN);               // sombra de baixo
    vga12h_vline (x + 41, y + 12, 20, C_BROWN);
}

// Rede: placa com chips, porta RJ45 e LED de link
static void draw_icon_img_net(int x, int y) {
    ic_shadow(x + 2, y + 4, 42, 22);
    ic_box(x + 2, y + 4, 42, 22, C_GREEN, 1);
    vga12h_hline(x + 3, y + 5, 40, C_LGREEN);                // brilho da placa
    ic_box(x + 6,  y + 8, 11, 8, C_DGRAY, 1);                // chips
    ic_box(x + 21, y + 8, 8,  8, C_DGRAY, 1);
    ic_box(x + 32, y + 9, 10, 9, C_LGRAY, 0);                // porta RJ45 afundada
    vga12h_rect(x + 34, y + 12, 6, 4, C_BLACK);
    vga12h_rect(x + 6, y + 19, 4, 4, rtl8139_present() ? C_LGREEN : C_LGRAY);   // LED de link
    vga12h_border(x + 6, y + 19, 4, 4, C_BLACK);
    for (int i = 0; i < 8; i++)                               // contatos dourados na borda
        vga12h_rect(x + 8 + i * 4, y + 27, 2, 5, C_YELLOW);
    vga12h_hline(x + 8, y + 32, 30, C_BROWN);
}

// Browser: janelinha com barra azul e um globo
static void draw_icon_img_browser(int x, int y) {
    ic_shadow(x + 2, y + 1, 42, 32);
    ic_box(x + 2, y + 1, 42, 32, C_LGRAY, 1);
    vga12h_rect(x + 4, y + 3, 38, 6, C_BLUE);                // barra de titulo
    vga12h_rect(x + 6,  y + 5, 2, 2, C_WHITE);
    vga12h_rect(x + 10, y + 5, 2, 2, C_WHITE);
    ic_box(x + 4, y + 10, 38, 21, C_WHITE, 0);               // area da pagina
    // globo
    ic_disc(x + 23, y + 21, 8, C_BLUE);
    ic_disc(x + 23, y + 21, 7, C_LCYAN);
    vga12h_rect(x + 18, y + 17, 5, 3, C_GREEN);              // continentes
    vga12h_rect(x + 22, y + 21, 6, 3, C_GREEN);
    vga12h_rect(x + 19, y + 24, 3, 2, C_GREEN);
    vga12h_hline(x + 16, y + 21, 15, C_BLUE);                // equador e meridiano
    vga12h_vline(x + 23, y + 14, 15, C_BLUE);
    vga12h_pixel(x + 20, y + 16, C_WHITE);                   // brilho
    vga12h_pixel(x + 21, y + 15, C_WHITE);
}

// Minas: ladrilho em relevo com uma mina
static void draw_icon_img_mines(int x, int y) {
    ic_shadow(x + 3, y + 2, 40, 31);
    ic_box(x + 3, y + 2, 40, 31, C_LGRAY, 1);
    int cx = x + 23, cy = y + 17;
    vga12h_hline(cx - 10, cy, 21, C_BLACK);                  // espinhos
    vga12h_vline(cx, cy - 10, 21, C_BLACK);
    for (int k = 4; k <= 8; k++) {
        vga12h_pixel(cx - k, cy - k, C_BLACK); vga12h_pixel(cx + k, cy - k, C_BLACK);
        vga12h_pixel(cx - k, cy + k, C_BLACK); vga12h_pixel(cx + k, cy + k, C_BLACK);
    }
    ic_disc(cx, cy, 6, C_BLACK);
    vga12h_rect(cx - 3, cy - 3, 3, 3, C_WHITE);              // brilho
    vga12h_rect(cx + 9, y + 6, 5, 3, C_LRED);                // bandeirinha no canto
    vga12h_vline(cx + 9, y + 6, 8, C_BLACK);
}

// Cobrinha: ladrilho verde com a cobra enrolada em S e a lingua de fora
static void draw_icon_img_snake(int x, int y) {
    ic_shadow(x + 3, y + 2, 40, 31);
    ic_box(x + 3, y + 2, 40, 31, C_DGRAY, 1);
    vga12h_rect(x + 9,  y + 7,  26, 4, C_GREEN);             // corpo em S
    vga12h_rect(x + 31, y + 7,  4, 12, C_GREEN);
    vga12h_rect(x + 11, y + 15, 24, 4, C_GREEN);
    vga12h_rect(x + 11, y + 15, 4, 12, C_GREEN);
    vga12h_rect(x + 11, y + 23, 18, 4, C_GREEN);
    vga12h_rect(x + 27, y + 21, 7, 7, C_LGREEN);             // cabeca
    vga12h_pixel(x + 29, y + 23, C_BLACK);                   // olhos
    vga12h_pixel(x + 32, y + 23, C_BLACK);
    vga12h_hline(x + 34, y + 26, 4, C_LRED);                 // lingua
}

// Aparencia: paleta de pintor com manchas de cor
static void draw_icon_img_palette(int x, int y) {
    ic_shadow(x + 3, y + 2, 40, 31);
    ic_box(x + 3, y + 2, 40, 31, C_LGRAY, 1);
    ic_disc(x + 23, y + 18, 13, C_BROWN);                    // a paleta
    ic_disc(x + 23, y + 18, 12, C_YELLOW);
    ic_disc(x + 28, y + 24, 3, C_LGRAY);                     // buraco do polegar
    ic_disc(x + 16, y + 13, 3, C_RED);
    ic_disc(x + 23, y + 9,  3, C_BLUE);
    ic_disc(x + 31, y + 12, 3, C_GREEN);
    ic_disc(x + 15, y + 22, 3, C_MAGENTA);
}

// Editor: folha com a ponta dobrada, linhas de texto e um lapis
static void draw_icon_img_editor(int x, int y) {
    ic_shadow(x + 6, y + 1, 32, 32);
    ic_box(x + 6, y + 1, 32, 32, C_WHITE, 1);
    vga12h_rect(x + 29, y + 2, 8, 8, C_LGRAY);               // dobra
    vga12h_hline(x + 29, y + 9, 8, C_BLACK);
    vga12h_vline(x + 29, y + 2, 8, C_BLACK);
    for (int i = 0; i < 5; i++)
        vga12h_hline(x + 10, y + 12 + i * 4, i == 4 ? 12 : 22, i == 0 ? C_BLUE : C_DGRAY);
    // lapis na diagonal, ponta pra baixo-esquerda
    for (int t = 0; t < 13; t++) {
        int px = x + 24 + t, py = y + 31 - t;
        uint8_t c = t < 2 ? C_BLACK : (t < 4 ? C_BROWN : (t > 10 ? C_LRED : C_YELLOW));
        vga12h_rect(px, py, 3, 3, c);
    }
    vga12h_pixel(x + 23, y + 33, C_BLACK);
}

// Sobre: botao redondo azul com um "i"
static void draw_icon_img_about(int x, int y) {
    int cx = x + 23, cy = y + 17;
    ic_disc(cx + 2, cy + 2, 15, TH_SHADOW);                  // sombra
    ic_disc(cx, cy, 15, C_BLACK);
    ic_disc(cx, cy, 14, C_BLUE);
    ic_disc(cx - 2, cy - 2, 10, C_LBLUE);                    // brilho
    ic_disc(cx + 1, cy + 1, 11, C_BLUE);
    vga12h_rect(cx - 2, cy - 9, 5, 4, C_WHITE);              // pingo do i
    vga12h_rect(cx - 2, cy - 3, 5, 12, C_WHITE);             // haste
    vga12h_rect(cx - 3, cy + 7, 7, 2, C_WHITE);              // pe
}

// Atalho de .bin/.cha: janelinha com um losango (azul = .bin, verde = .cha)
// e a setinha de "atalho" no canto
static void draw_icon_img_shortcut(int x, int y, uint8_t diamond_color) {
    ic_shadow(x + 4, y + 1, 38, 29);
    ic_box(x + 4, y + 1, 38, 29, C_LGRAY, 1);
    ic_box(x + 7, y + 4, 32, 23, C_WHITE, 0);
    int cx = x + 23, cy = y + 15;
    for (int r = 0; r <= 8; r++) {                           // losango com contorno
        vga12h_hline(cx - (8 - r) - 1, cy - r, (8 - r) * 2 + 3, C_BLACK);
        vga12h_hline(cx - (8 - r) - 1, cy + r, (8 - r) * 2 + 3, C_BLACK);
    }
    for (int r = 0; r <= 7; r++) {
        vga12h_hline(cx - (7 - r), cy - r, (7 - r) * 2 + 1, diamond_color);
        vga12h_hline(cx - (7 - r), cy + r, (7 - r) * 2 + 1, diamond_color);
    }
    ic_box(x + 3, y + 24, 12, 11, C_WHITE, 1);               // selo do atalho
    vga12h_hline(x + 6, y + 31, 6, C_BLACK);                 // seta ↗
    vga12h_vline(x + 11, y + 27, 5, C_BLACK);
    for (int k = 0; k < 4; k++) vga12h_pixel(x + 6 + k, y + 31 - k, C_BLACK);
}

static inline void icon_pos(int di, int *ox, int *oy) {
    dicon_pixel_pos(&dicons[di], ox, oy);
}

// Tem alguma janela aberta por cima desse ponto? (minimizada so ocupa a barra de titulo)
static int window_covers(int mx_, int my_) {
    for (int i = 0; i < BALLOON_MAX_WINDOWS; i++) {
        if (!windows[i].active) continue;
        int h = windows[i].minimized ? TITLEBAR_H : windows[i].h;
        if (mx_ >= windows[i].x && mx_ < windows[i].x + windows[i].w &&
            my_ >= windows[i].y && my_ < windows[i].y + h) return 1;
    }
    return 0;
}

// O icone so recebe o clique se o ponto nao estiver escondido atras de uma janela
static int hit_icon(int di, int mx_, int my_) {
    if (!dicons[di].used) return 0;
    int ix, iy;
    icon_pos(di, &ix, &iy);
    if (!(mx_ >= ix && mx_ < ix + ICON_IMG_W && my_ >= iy && my_ < iy + ICON_TOTAL_H)) return 0;
    return !window_covers(mx_, my_);
}

// Desenho de cada programa embutido, na ordem de icon_defs[] (serve pro desktop e pra dock)
static void draw_builtin_icon(int i, int x, int y) {
    static void (*const img[])(int, int) = {
        draw_icon_img_terminal, draw_icon_img_files, draw_icon_img_net, draw_icon_img_browser,
        draw_icon_img_mines, draw_icon_img_editor, draw_icon_img_about, draw_icon_img_snake,
        draw_icon_img_palette
    };
    if (i >= 0 && i < (int)(sizeof img / sizeof img[0])) img[i](x, y);
}

static void draw_icon(int di) {
    if (!dicons[di].used) return;
    int ix, iy;
    icon_pos(di, &ix, &iy);
    if (di == icon_selected)
        vga12h_border(ix - 3, iy - 3, ICON_IMG_W + 6, ICON_IMG_H + 6, C_WHITE);   // moldura na imagem

    if (dicons[di].kind == ICON_KIND_BUILTIN) {
        draw_builtin_icon(dicons[di].builtin_idx, ix, iy);
    } else {
        uint8_t dcolor = C_GREEN;   // .cha (padrao)
        char e0 = path_ext0(dicons[di].path);
        if (e0=='b' || e0=='B') dcolor = C_BLUE;   // .bin
        draw_icon_img_shortcut(ix, iy, dcolor);
    }

    const char *lbl = dicons[di].label;
    int lx  = ix + (ICON_IMG_W - vga12h_textpx(lbl)) / 2;
    int ly  = iy + ICON_IMG_H + ICON_GAP_Y;
    if (di == icon_selected) {
        // selecionado: texto branco sobre uma tarja azul
        vga12h_rect  (lx - 2, ly - 2, vga12h_textpx(lbl) + 4, 13, TH_SELECT);
        vga12h_text_tr(lx, ly - 1, lbl, C_WHITE);
    } else {
        // normal: texto branco com sombra preta, legivel em qualquer fundo
        vga12h_text_tr(lx + 1, ly, lbl, C_BLACK);
        vga12h_text_tr(lx,     ly - 1, lbl, C_WHITE);
    }
}

// ----------------------------------------------------------------
// Dock (barra de aplicativos flutuante)
// ----------------------------------------------------------------
#define DOCK_ICON_W        ICON_IMG_W
#define DOCK_ICON_H        ICON_IMG_H
#define DOCK_PAD_X         8
#define DOCK_PAD_Y         6
#define DOCK_GAP           6
#define DOCK_MARGIN_BOTTOM 4

#define DOCK_W  (ICON_COUNT*DOCK_ICON_W + (ICON_COUNT-1)*DOCK_GAP + DOCK_PAD_X*2)
#define DOCK_H  (DOCK_ICON_H + DOCK_PAD_Y*2 + 4)
#define DOCK_X  ((VGA12_W - DOCK_W) / 2)
#define DOCK_Y  (VGA12_H - DOCK_H - DOCK_MARGIN_BOTTOM)

static int dock_icon_x(int i) {
    return DOCK_X + DOCK_PAD_X + i * (DOCK_ICON_W + DOCK_GAP);
}
static int dock_icon_y(void) {
    return DOCK_Y + DOCK_PAD_Y;
}

// Qual icone da dock abre a janela com esse titulo (-1 = nenhum)
static int dock_icon_of(const char *t) {
    for (int i = 0; i < ICON_COUNT; i++) {
        const char *r = icon_defs[i].win_title;
        int k = 0;
        while (r[k] && r[k] == t[k]) k++;
        if (!r[k] && !t[k]) return i;
    }
    return -1;
}

// Procura janela aberta correspondente ao ícone idx (mesma lógica de dedupe usada em icon_open_window)
static int find_window_for_icon(int idx) {
    const char *r = icon_defs[idx].win_title;
    for (int i = 0; i < BALLOON_MAX_WINDOWS; i++) {
        if (!windows[i].active) continue;
        const char *t = windows[i].title;
        int eq = 1;
        for (int k = 0; r[k] || t[k]; k++)
            if (t[k] != r[k]) { eq = 0; break; }
        if (eq) return i;
    }
    return -1;
}

static void draw_dock(void) {
    // o clip ja corta o que sai da area; o fundo e barato, os icones so se tocam o retangulo
    vga12h_border(DOCK_X, DOCK_Y, DOCK_W, DOCK_H, C_BLACK);
    draw_bevel   (DOCK_X + 1, DOCK_Y + 1, DOCK_W - 2, DOCK_H - 2, 1);

    for (int i = 0; i < ICON_COUNT; i++) {
        int ix = dock_icon_x(i);
        int iy = dock_icon_y();
        if (!rd_hit(ix - 3, DOCK_Y, DOCK_ICON_W + 6, DOCK_H)) continue;   // fora da area suja
        int win = find_window_for_icon(i);

        int mini = (win >= 0 && windows[win].minimized);
        if (win >= 0 && !mini)                            // programa aberto: botao afundado
            draw_bevel(ix - 2, iy - 2, DOCK_ICON_W + 4, DOCK_ICON_H + 4, 0);

        draw_builtin_icon(i, ix, iy);

        // Indicador embaixo do icone: tracinho cheio = janela aberta;
        // tracejado = janela minimizada (so a barra de titulo na tela)
        if (win >= 0) {
            int dx = ix + DOCK_ICON_W / 2 - 4;
            int dy = DOCK_Y + DOCK_H - 5;
            if (!mini) vga12h_rect(dx, dy, 9, 2, TH_SELECT);
            else for (int k = 0; k < 9; k += 3) vga12h_rect(dx + k, dy, 2, 2, TH_SELECT);
        }
    }
}

// ---- Dica com o nome do programa (aparece depois de uns instantes com o mouse parado) ----
// Fica em variavel global e e desenhada por ultimo no balloon_redraw_rect; assim qualquer
// repintura parcial (uma janela passando por baixo, por exemplo) ja a trata sozinha.
static int dock_tip = -1;                  // icone com a dica visivel (-1 = nenhuma)
static void dock_tip_rect(int i, int *x, int *y, int *w, int *h) {
    int tw = vga12h_textpx(icon_defs[i].label) + 10;
    int cx = dock_icon_x(i) + DOCK_ICON_W / 2;
    int tx = cx - tw / 2;
    if (tx < 2) tx = 2;
    if (tx + tw > VGA12_W - 2) tx = VGA12_W - 2 - tw;
    *x = tx; *y = DOCK_Y - 20; *w = tw; *h = 16;
}
static void draw_dock_tip(void) {
    if (dock_tip < 0) return;
    int x, y, w, h; dock_tip_rect(dock_tip, &x, &y, &w, &h);
    if (!rd_hit(x, y, w + SHADOW_SZ, h + SHADOW_SZ)) return;
    draw_shadow(x, y, w, h);
    vga12h_rect  (x, y, w, h, C_YELLOW);       // amarelo claro, como as dicas classicas
    vga12h_border(x, y, w, h, C_BLACK);
    vga12h_text_tr(x + 5, y + 2, icon_defs[dock_tip].label, C_BLACK);
}
static void dock_tip_set(int i) {          // mostra (i >= 0) ou esconde (i < 0) a dica
    if (i == dock_tip) return;
    int old = dock_tip;
    dock_tip = i;
    int x, y, w, h;
    if (old >= 0) { dock_tip_rect(old, &x, &y, &w, &h); balloon_redraw_rect(x, y, w + SHADOW_SZ, h + SHADOW_SZ); }
    if (i >= 0)   { dock_tip_rect(i,   &x, &y, &w, &h); balloon_redraw_rect(x, y, w + SHADOW_SZ, h + SHADOW_SZ); }
}

static int hit_dock(int mx_, int my_) {
    if (mx_ < DOCK_X || mx_ >= DOCK_X + DOCK_W) return -1;
    if (my_ < DOCK_Y || my_ >= DOCK_Y + DOCK_H) return -1;
    for (int i = 0; i < ICON_COUNT; i++) {
        int ix = dock_icon_x(i);
        if (mx_ >= ix && mx_ < ix + DOCK_ICON_W) return i;
    }
    return -1;
}

// ----------------------------------------------------------------
// Terminal gráfico
// ----------------------------------------------------------------
// Cor atual do terminal de texto (as mesmas variaveis que "color" e "bgcolor" mexem)
static uint8_t gt_attr(void) {
    return (uint8_t)(((terminal_get_bg() & 15) << 4) | (terminal_get_fg() & 15));
}

static void gt_mark(int r) { if (r < gt_lo) gt_lo = r; if (r > gt_hi) gt_hi = r; }

static void gt_clear_line(int r) {
    int s = r % GT_LINES;
    for (int c = 0; c < GTERM_COLS; c++) { gt_ch[s][c] = 0; gt_cl[s][c] = 0; }
}

static void gt_newline(void) {
    gt_col = 0;
    gt_row++;
    gt_clear_line(gt_row);
    gt_mark(gt_row);
}

static void gt_putc(char c) {
    if (gt_col >= GTERM_COLS) gt_newline();            // quebra automatica
    int s = gt_row % GT_LINES;
    gt_ch[s][gt_col] = c;
    gt_cl[s][gt_col] = gt_attr();
    gt_col++;
    gt_mark(gt_row);
}

// Mostra o que ja chegou (limitado a ~25 vezes por segundo): assim um comando comprido,
// como o wget, vai aparecendo na tela enquanto roda em vez de so no final.
static void gt_flush(void) {
    uint32_t now = timer_get_ticks();
    if (now - gt_flush_t < 40) return;
    gt_flush_t = now;
    gterm_redraw_only();
}

// Tudo que os comandos escrevem passa por aqui (terminal_set_hook)
static void gterm_hook(char c) {
    switch (c) {
    case '\r': gt_col = 0; gt_flush(); return;                 // volta ao comeco (barras de progresso)
    case '\n': gt_newline(); gt_flush(); return;
    case '\b': if (gt_col > 0) gt_col--; return;
    case '\t': do { gt_putc(' '); } while (gt_col % 8); return;   // proxima parada de tab
    case '\f': gterm_clear(); return;                          // terminal_clear()
    default: break;
    }
    if ((unsigned char)c < 32) return;
    gt_putc(c);
}

static void gterm_clear(void) {
    for (int r = 0; r < GT_LINES; r++) gt_clear_line(r);
    gt_row = 0; gt_col = 0;
    gt_scroll = 0;
    gt_drawn_top = -1;                                         // forca redesenho total
}

// Escreve o prompt do shell na linha atual e marca onde a digitacao comeca
static void gt_print_prompt(void) {
    char p[96];
    shell_build_prompt(p, sizeof p);
    for (int i = 0; p[i]; i++) gt_putc(p[i]);
    gt_in_row = gt_row;
    gt_pcol   = gt_col;
    gt_in_max = GTERM_COLS - gt_pcol - 1;
    if (gt_in_max < 1) gt_in_max = 1;
    gt_mark(gt_row);
}

// Copia a linha digitada pras celulas da tela (e apaga a sobra de quando se apaga caracteres)
static void gt_input_render(void) {
    int s = gt_in_row % GT_LINES;
    uint8_t a = gt_attr();
    for (int c = gt_pcol; c < GTERM_COLS; c++) {
        int i = c - gt_pcol;
        if (i < gt_in_len)      { gt_ch[s][c] = gt_in[i]; gt_cl[s][c] = a; }
        else if (i == gt_in_len){ gt_ch[s][c] = ' ';      gt_cl[s][c] = a; }
        else if (gt_ch[s][c])   { gt_ch[s][c] = 0;        gt_cl[s][c] = 0; }
    }
    gt_row = gt_in_row;
    gt_col = gt_pcol + gt_in_len;
    gt_mark(gt_in_row);
}

static void gterm_input_clear_and_prompt(void) {
    gt_in[0] = 0; gt_in_len = 0; gt_in_cur = 0;
    gt_print_prompt();
    gt_input_render();
}

static void gterm_open(int win_id) {
    gterm_clear();
    gt_in[0] = 0; gt_in_len = 0; gt_in_cur = 0;
    gt_win_id = win_id;
    gt_busy = 0;
    gt_lo = 0; gt_hi = 0;
    const char *msg = "FreeRootSD/OS  -  Terminal Balloon";
    for (int i = 0; msg[i]; i++) gterm_hook(msg[i]);
    gterm_hook('\n');
    const char *msg2 = "Digite 'help' para ver os comandos disponiveis.";
    for (int i = 0; msg2[i]; i++) gterm_hook(msg2[i]);
    gterm_hook('\n');
    gterm_hook('\n');                                          // linha em branco, como no modo texto
    gterm_input_clear_and_prompt();
}

// ---- Desenho ----

static int gt_vis_for(int ch) {
    int v = (ch - 2 * GT_PAD_V) / GT_LH;
    return v < 1 ? 1 : (v > GT_VIS_MAX ? GT_VIS_MAX : v);
}

// Primeira linha absoluta visivel (limita a rolagem ao que ainda esta guardado)
static int gt_top_for(int vis) {
    int bottom = gt_row - vis + 1;
    if (bottom < 0) bottom = 0;
    int oldest = gt_row - (GT_LINES - 1);
    if (oldest < 0) oldest = 0;
    int max_scroll = bottom - oldest;
    if (max_scroll < 0) max_scroll = 0;
    if (gt_scroll > max_scroll) gt_scroll = max_scroll;
    if (gt_scroll < 0) gt_scroll = 0;
    return bottom - gt_scroll;
}

// Desenha uma linha da tela em (x, y). cur_col >= 0 desenha o cursor (bloco invertido) nela.
static void gt_draw_line(int x, int y, int cw, int abs, int cur_col) {
    int oldest = gt_row - (GT_LINES - 1);
    int ok = (abs >= 0 && abs <= gt_row && abs >= oldest);
    int s = ok ? abs % GT_LINES : 0;
    int maxc = (cw - 2 * GT_PAD) / 8;
    if (maxc > GTERM_COLS) maxc = GTERM_COLS;
    // O texto e pintado com fundo opaco, entao o fundo so precisa ser pintado nos vaos entre
    // os trechos de texto (e nas pontas); nada e pintado duas vezes.
    int fx = x;                                              // ate onde a linha ja foi pintada
    if (ok) {
        int c = 0;
        while (c < maxc) {
            if (!gt_ch[s][c]) { c++; continue; }
            uint8_t a = gt_cl[s][c];
            char run[GTERM_COLS + 1]; int n = 0, c0 = c;
            while (c < maxc && gt_ch[s][c] && gt_cl[s][c] == a) run[n++] = gt_ch[s][c++];
            run[n] = 0;
            int rx = x + GT_PAD + c0 * 8;
            if (rx > fx) vga12h_rect(fx, y, rx - fx, GT_LH, GT_BG);       // vao antes do trecho
            vga12h_mono16(rx, y, run, a & 15, (uint8_t)(a >> 4));
            fx = rx + n * 8;
        }
    }
    if (fx < x + cw) vga12h_rect(fx, y, x + cw - fx, GT_LH, GT_BG);       // o que sobrou ate a direita
    if (cur_col >= 0) {
        if (cur_col >= maxc) cur_col = maxc - 1;
        char ch[2] = { ' ', 0 };
        uint8_t a = gt_attr();
        if (ok && gt_ch[s][cur_col]) { ch[0] = gt_ch[s][cur_col]; a = gt_cl[s][cur_col]; }
        uint8_t fg = (uint8_t)(a >> 4), bg = (uint8_t)(a & 15);
        if (fg == bg) { fg = 0; bg = 7; }
        vga12h_mono16(x + GT_PAD + cur_col * 8, y, ch, fg, bg);        // cores trocadas = cursor em bloco
    }
}

static int gt_cursor_for(int abs) {
    if (gt_busy || gt_scroll != 0 || abs != gt_in_row) return -1;
    int c = gt_pcol + gt_in_cur;
    return c;
}

// Repinta so o que mudou (chamado depois de cada tecla e durante a saida de comandos)
static void gterm_redraw_only(void) {
    if (gt_win_id < 0 || !windows[gt_win_id].active || windows[gt_win_id].minimized) return;
    Window *w = &windows[gt_win_id];
    int cx = w->x + 1, cy = w->y + TITLEBAR_H + 1;
    int cw = w->w - 2, ch = w->h - TITLEBAR_H - 2;
    int vis = gt_vis_for(ch);
    int top = gt_top_for(vis);

    cursor_erase();
    int full = (top != gt_drawn_top);
    // Rolou (saida de comando, PgUp/PgDn): as linhas que continuam na tela so mudam de lugar.
    // Em vez de repintar tudo, move a area das linhas pela VRAM e pinta so as que entraram.
    int new_lo = 0, new_hi = 0;                       // faixa de linhas (indices na tela) que entraram
    if (full && gt_drawn_top >= 0) {
        int delta = top - gt_drawn_top;               // > 0: o texto sobe
        int ad = delta < 0 ? -delta : delta;
        if (ad < vis && win_exposed(gt_win_id)) {
            vga12h_scroll_v(cx, cy + GT_PAD_V, cw, vis * GT_LH, -delta * GT_LH);
            full = 0;
            if (delta > 0) { new_lo = vis - ad; new_hi = vis; }
            else           { new_lo = 0;        new_hi = ad;  }
        }
    }
    for (int r = 0; r < vis; r++) {
        int abs = top + r;
        if (!full && !(r >= new_lo && r < new_hi) &&
            !((abs >= gt_lo && abs <= gt_hi) || abs == gt_cur_drawn || abs == gt_in_row)) continue;
        gt_draw_line(cx, cy + GT_PAD_V + r * GT_LH, cw, abs, gt_cursor_for(abs));
    }
    gt_drawn_top = top;
    gt_cur_drawn = (gt_cursor_for(gt_in_row) >= 0) ? gt_in_row : -1;
    gt_lo = 1 << 30; gt_hi = -1;
    cursor_draw(mouse_x(), mouse_y());
}

static void draw_gterm_content(int x, int y, int w, int h) {
    int vis = gt_vis_for(h);
    int top = gt_top_for(vis);
    // As linhas ja pintam a largura toda; aqui so as faixas de cima e de baixo (margens)
    vga12h_rect(x, y, w, GT_PAD_V, GT_BG);
    int bot = y + GT_PAD_V + vis * GT_LH;
    if (bot < y + h) vga12h_rect(x, bot, w, y + h - bot, GT_BG);
    for (int r = 0; r < vis; r++) {
        int abs = top + r;
        gt_draw_line(x, y + GT_PAD_V + r * GT_LH, w, abs, gt_cursor_for(abs));
    }
    gt_drawn_top = top;
    gt_cur_drawn = (gt_cursor_for(gt_in_row) >= 0) ? gt_in_row : -1;
    gt_lo = 1 << 30; gt_hi = -1;
}

// ---- Execucao e historico ----

static void gterm_execute(char *cmd) {
    char *p = cmd;
    while (*p == ' ') p++;
    if ((p[0]=='c' && p[1]=='l' && p[2]=='e' && p[3]=='a' && p[4]=='r' && !p[5]) ||
        (p[0]=='c' && p[1]=='l' && p[2]=='s' && !p[3])) {
        gterm_clear();
        return;
    }
    terminal_set_hook(gterm_hook);
    parse_and_execute(cmd);
    terminal_set_hook(0);
}

static void gt_hist_push(const char *cmd) {
    if (!cmd[0]) return;
    // nao duplica o ultimo
    if (gt_hist_count > 0) {
        int last = (gt_hist_head - 1 + GT_HIST_MAX) % GT_HIST_MAX;
        const char *a = gt_hist[last];
        int i = 0;
        while (a[i] && a[i] == cmd[i]) i++;
        if (!a[i] && !cmd[i]) return;
    }
    int i = 0;
    while (cmd[i] && i < GTERM_COLS) { gt_hist[gt_hist_head][i] = cmd[i]; i++; }
    gt_hist[gt_hist_head][i] = '\0';
    gt_hist_head = (gt_hist_head + 1) % GT_HIST_MAX;
    if (gt_hist_count < GT_HIST_MAX) gt_hist_count++;
}

static const char *gt_hist_get(int idx) {
    if (idx < 0 || idx >= gt_hist_count) return 0;
    int slot = (gt_hist_head - 1 - idx + GT_HIST_MAX * 2) % GT_HIST_MAX;
    return gt_hist[slot];
}

// ---- Teclado ----

static void gt_set_input(const char *s) {
    gt_in_len = 0;
    while (s[gt_in_len] && gt_in_len < gt_in_max) { gt_in[gt_in_len] = s[gt_in_len]; gt_in_len++; }
    gt_in[gt_in_len] = 0;
    gt_in_cur = gt_in_len;
}

static void gterm_key(int key) {
    if (key < 0) return;

    // Rolagem pra tras / pra frente (PgUp/PgDn): nao mexe na digitacao
    if (key == KEY_PGUP || key == KEY_PGDN) {
        Window *w = &windows[gt_win_id];
        int vis = gt_vis_for(w->h - TITLEBAR_H - 2);
        gt_scroll += (key == KEY_PGUP) ? (vis - 1) : -(vis - 1);
        if (gt_scroll < 0) gt_scroll = 0;
        gterm_redraw_only();
        return;
    }
    if (gt_scroll != 0) { gt_scroll = 0; }              // qualquer outra tecla volta pro fim

    if (key == '\n' || key == '\r') {
        char cmd[GTERM_COLS + 1];
        gt_in[gt_in_len] = 0;
        for (int i = 0; i <= gt_in_len; i++) cmd[i] = gt_in[i];
        gt_input_render();
        gterm_hook('\n');                               // a linha digitada fica na tela, como no modo texto
        gt_hist_push(cmd);
        gt_hist_idx = -1;
        gt_in[0] = 0; gt_in_len = 0; gt_in_cur = 0;
        gt_busy = 1;
        gt_flush_t = 0;
        if (cmd[0]) gterm_execute(cmd);
        gt_busy = 0;
        gterm_hook('\n');                               // linha em branco antes do proximo prompt
        gterm_input_clear_and_prompt();
        gt_drawn_top = -1;                              // depois de um comando, repinta tudo
        gterm_redraw_only();
        return;
    }
    if (key == '\b') {
        if (gt_in_cur > 0) {
            for (int i = gt_in_cur - 1; i < gt_in_len - 1; i++) gt_in[i] = gt_in[i + 1];
            gt_in_len--; gt_in_cur--; gt_in[gt_in_len] = 0;
        }
    } else if (key == KEY_DEL) {
        if (gt_in_cur < gt_in_len) {
            for (int i = gt_in_cur; i < gt_in_len - 1; i++) gt_in[i] = gt_in[i + 1];
            gt_in_len--; gt_in[gt_in_len] = 0;
        }
    } else if (key == KEY_LEFT)  { if (gt_in_cur > 0) gt_in_cur--; }
    else if (key == KEY_RIGHT)   { if (gt_in_cur < gt_in_len) gt_in_cur++; }
    else if (key == KEY_HOME)    { gt_in_cur = 0; }
    else if (key == KEY_END)     { gt_in_cur = gt_in_len; }
    else if (key == 21) {                               // Ctrl+U: apaga a linha
        gt_in[0] = 0; gt_in_len = 0; gt_in_cur = 0;
    } else if (key == 3) {                              // Ctrl+C: abandona a linha
        gt_input_render();
        gterm_hook('^'); gterm_hook('C'); gterm_hook('\n');
        gterm_hook('\n');
        gterm_input_clear_and_prompt();
        gt_hist_idx = -1;
    } else if (key == 12) {                             // Ctrl+L: limpa a tela, mantem o que esta digitado
        gterm_clear();
        gt_print_prompt();
    } else if (key == KEY_ESC) {
        if (gt_in_len > 0) { gt_in[0] = 0; gt_in_len = 0; gt_in_cur = 0; }   // ESC apaga a linha...
        else {                                                              // ...e com a linha vazia fecha
            terminal_set_hook(0);
            int wid = gt_win_id;
            gt_win_id = -1;
            balloon_close(wid);
            return;
        }
    } else if (key == '\t') {                           // completar com TAB, igual ao modo texto
        char list[160];
        gt_in[gt_in_len] = 0;
        int n = shell_complete(gt_in, &gt_in_len, &gt_in_cur, gt_in_max, list, sizeof list);
        if (n > 1) {                                    // varios candidatos: lista embaixo e prompt de novo
            gt_input_render();
            gterm_hook('\n');
            for (int i = 0; list[i]; i++) gterm_hook(list[i]);
            gterm_hook('\n');
            gt_print_prompt();
        }
    } else if (key == KEY_UP || key == KEY_DOWN) {
        if (key == KEY_UP && gt_hist_idx + 1 >= gt_hist_count) return;
        if (key == KEY_DOWN && gt_hist_idx == -1) return;
        if (key == KEY_UP && gt_hist_idx == -1) {       // guarda o que estava sendo digitado
            int i = 0;
            while (i < gt_in_len) { gt_saved[i] = gt_in[i]; i++; }
            gt_saved[i] = '\0';
        }
        gt_hist_idx += (key == KEY_UP) ? 1 : -1;
        gt_set_input((gt_hist_idx == -1) ? gt_saved : gt_hist_get(gt_hist_idx));
    } else if (key >= 32 && key <= 126) {
        if (gt_in_len < gt_in_max) {
            for (int i = gt_in_len; i > gt_in_cur; i--) gt_in[i] = gt_in[i - 1];
            gt_in[gt_in_cur++] = (char)key;
            gt_in_len++; gt_in[gt_in_len] = 0;
        }
    }
    gt_input_render();
    gterm_redraw_only();
}

// ----------------------------------------------------------------
// Explorador de arquivos
// ----------------------------------------------------------------
// "X:/A/B" da pasta aberta (ou "X:/" na raiz)
static void fexp_dirpath(char *out, int n) {
    int i = 0;
    out[i++] = fexp.drive; out[i++] = ':';
    if (!fexp.path[0]) out[i++] = '/';
    for (int k = 0; fexp.path[k] && i < n - 1; k++) out[i++] = fexp.path[k];
    out[i] = 0;
}

// Caminho completo da entrada idx ("X:/A/B/nome.ext")
static void fexp_fullpath(int idx, char *out, int n) {
    fexp_dirpath(out, n);
    int i = 0; while (out[i]) i++;
    if (out[i-1] != '/' && i < n - 1) out[i++] = '/';
    for (int k = 0; fexp.names[idx][k] && i < n - 1; k++) out[i++] = fexp.names[idx][k];
    if (fexp.ext[idx][0]) {
        if (i < n - 1) out[i++] = '.';
        for (int k = 0; fexp.ext[idx][k] && i < n - 1; k++) out[i++] = fexp.ext[idx][k];
    }
    out[i] = 0;
}

static int fexp_cb(const vfs_ent_t *e, void *ud) {
    int want_dirs = *(int *)ud;
    if ((e->is_dir != 0) != want_dirs) return 0;
    if (fexp.entry_count >= 64) return 1;
    int n = fexp.entry_count++;
    int dot = -1, len = 0;
    while (e->name[len]) { if (e->name[len] == '.') dot = len; len++; }
    int nlen = (e->is_dir || dot < 0) ? len : dot;
    if (nlen > 8) nlen = 8;
    for (int k = 0; k < nlen; k++) fexp.names[n][k] = e->name[k];
    fexp.names[n][nlen] = 0;
    fexp.ext[n][0] = 0;
    if (!e->is_dir && dot >= 0) {
        int k = 0;
        for (int p = dot + 1; e->name[p] && k < 3; p++) fexp.ext[n][k++] = e->name[p];
        fexp.ext[n][k] = 0;
    }
    fexp.is_dir[n] = e->is_dir ? 1 : 0;
    return 0;
}

static void fexp_load_entries(void) {
    fexp.entry_count = 0;
    fexp.err = 0;
    if (fexp.path[0]) {
        fexp.is_dir[0] = 1;
        fexp.names[0][0] = '.'; fexp.names[0][1] = '.'; fexp.names[0][2] = 0;
        fexp.ext[0][0] = 0;
        fexp.entry_count = 1;
    }
    char dp[64]; fexp_dirpath(dp, sizeof dp);
    int want = 1;
    int rc = vfs_listdir(dp, fexp_cb, &want);      // pastas primeiro
    if (rc >= 0) { want = 0; rc = vfs_listdir(dp, fexp_cb, &want); }
    if (rc < 0) fexp.err = rc;
    if (fexp.selected >= fexp.entry_count) fexp.selected = -1;
    if (fexp.scroll > fexp.entry_count - 1) fexp.scroll = 0;
    if (fexp.scroll < 0) fexp.scroll = 0;
}

static int fexp_open_dir(int idx) {          // 1 = entrou na pasta (e a lista mudou), 0 = nada mudou
    if (idx < 0 || idx >= fexp.entry_count) return 0;
    if (!fexp.is_dir[idx]) return 0;
    if (fexp.names[idx][0] == '.' && fexp.names[idx][1] == '.' && fexp.names[idx][2] == 0) {
        int last = 0;
        for (int i = 0; fexp.path[i]; i++) if (fexp.path[i] == '/') last = i;
        fexp.path[last] = 0;                        // "/A/B" -> "/A" -> ""
    } else {
        int i = 0; while (fexp.path[i]) i++;
        int nl = 0; while (fexp.names[idx][nl]) nl++;
        if (i + 1 + nl >= (int)sizeof fexp.path) return 0;     // fundo demais, nao cabe
        fexp.path[i++] = '/';
        for (int k = 0; k < nl; k++) fexp.path[i++] = fexp.names[idx][k];
        fexp.path[i] = 0;
    }
    fexp.scroll = 0;
    fexp.selected = -1;
    fexp.msg[0] = 0;
    fexp_load_entries();
    return 1;
}

// "Impressao digital" da lista (nomes, tipos, quantidade, erro). Serve pra saber se reler a
// pasta mudou alguma coisa: se nao mudou, nao tem por que repintar.
static uint32_t fexp_sig(void) {
    uint32_t h = 5381u + (uint32_t)fexp.entry_count + ((uint32_t)fexp.err << 8);
    for (int i = 0; i < fexp.entry_count; i++) {
        for (const char *c = fexp.names[i]; *c; c++) h = ((h << 5) + h) ^ (uint8_t)*c;
        for (const char *c = fexp.ext[i];   *c; c++) h = ((h << 5) + h) ^ (uint8_t)*c;
        h = ((h << 5) + h) ^ (uint32_t)(fexp.is_dir[i] ? 0x80 : 0x01);
    }
    return h;
}

// Relê a pasta aberta. Devolve 1 se a lista ficou diferente da que estava na tela.
static int fexp_reload(void) {
    uint32_t antes = fexp_sig();
    int sel = fexp.selected, scr = fexp.scroll;
    fexp_load_entries();
    return fexp_sig() != antes || sel != fexp.selected || scr != fexp.scroll;
}

static void fexp_set_drive(char letter) {
    if (!vfs_drive_exists(letter)) return;
    fexp.drive = letter;
    fexp.msg[0] = 0;
    fexp.path[0] = 0;
    fexp.scroll = 0;
    fexp.selected = -1;
    fexp_load_entries();
}

static void fexp_init_win(void) {
    fexp.active = 1;
    fexp.drive = vfs_drive_exists('C') ? 'C' : (vfs_drive_exists(vfs_active()) ? vfs_active() : 'A');
    fexp.path[0] = 0;
    fexp.selected = -1;
    fexp.scroll = 0;
    fexp_load_entries();
}

// Layout do explorador (coordenadas relativas ao canto do conteudo da janela).
// Os mesmos numeros servem pra desenhar e pra descobrir onde o clique caiu, entao
// as duas coisas nunca desencontram.
#define FX_PATH_Y    4                      // campo com o caminho
#define FX_LIST_TOP  24                     // topo da caixa da lista
#define FX_HDR_H     14                     // cabecalho "Nome / Tipo"
#define FX_ROWS_Y    (FX_LIST_TOP + 2 + FX_HDR_H)   // primeira linha de arquivo
#define FX_STATUS_H  16
#define FX_CHIP_W    24                     // botoes de unidade ao lado do caminho
#define FX_COL2      128                    // onde comeca a coluna "Tipo" (a partir da lista)

// Onde comecam os botoes de unidade (x relativo) e qual unidade esta sob o clique (0 = nenhuma)
static int fx_chips_x(int cw) { return cw - UI_PAD - vfs_drive_count() * (FX_CHIP_W + 2); }
static char fx_chip_at(int cw, int cx, int cy) {
    if (cy < FX_PATH_Y || cy >= FX_PATH_Y + UI_FIELD_H) return 0;
    int x0 = fx_chips_x(cw);
    if (cx < x0) return 0;
    int i = (cx - x0) / (FX_CHIP_W + 2);
    return i < vfs_drive_count() ? vfs_drive_letter(i) : 0;
}

static void fx_geom(int cw, int ch, int *vis, int *sbx, int *sby, int *sbh) {
    int list_w = cw - 2 * UI_PAD;
    int list_h = ch - FX_LIST_TOP - FX_STATUS_H - 6;
    if (vis) { int v = (FX_LIST_TOP + list_h - 2 - FX_ROWS_Y) / UI_ROW_H; *vis = v < 1 ? 1 : v; }
    if (sbx) *sbx = UI_PAD + list_w - 2 - UI_SB_W;
    if (sby) *sby = FX_LIST_TOP + 2;
    if (sbh) *sbh = list_h - 4;
}

// Linha (indice na lista inteira) sob o ponto (cx, cy) relativo ao conteudo; -1 se nao e uma linha
static int fx_row_at(int cw, int ch, int cx, int cy) {
    int vis, sbx; fx_geom(cw, ch, &vis, &sbx, 0, 0);
    if (cx < UI_PAD + 2 || cx >= sbx || cy < FX_ROWS_Y) return -1;
    int r = (cy - FX_ROWS_Y) / UI_ROW_H;
    if (r >= vis) return -1;
    int idx = fexp.scroll + r;
    return (idx < fexp.entry_count) ? idx : -1;
}

static int ext_is(const char *e, const char *want) {
    for (int i = 0; i < 3; i++) {
        char a = e[i], b2 = want[i];
        if (a >= 'a' && a <= 'z') a = (char)(a - 32);
        if (a != b2) return 0;
        if (!a) return 1;
    }
    return 1;
}

static const char *fx_type_name(int idx) {
    if (fexp.is_dir[idx]) return "Pasta";
    const char *e = fexp.ext[idx];
    if (ext_is(e, "BIN") || ext_is(e, "CHA")) return "Programa";
    if (ext_is(e, "BMP")) return "Imagem";
    if (ext_is(e, "TXT")) return "Texto";
    return "Arquivo";
}

// Iconezinho de 12x12 de cada tipo
static void fx_icon(int x, int y, int idx) {
    if (fexp.is_dir[idx]) {
        vga12h_rect  (x, y + 1, 5, 3, C_BROWN);
        vga12h_rect  (x, y + 3, 12, 8, C_YELLOW);
        vga12h_border(x, y + 3, 12, 8, C_BROWN);
        vga12h_hline (x + 1, y + 4, 10, C_WHITE);
    } else if (fx_type_name(idx)[0] == 'P') {              // programa
        vga12h_rect  (x, y + 1, 12, 10, C_LGRAY);
        vga12h_border(x, y + 1, 12, 10, C_BLACK);
        vga12h_rect  (x + 1, y + 2, 10, 2, C_BLUE);
        vga12h_rect  (x + 3, y + 5, 6, 4, C_LBLUE);
    } else if (fx_type_name(idx)[0] == 'I') {              // imagem
        vga12h_rect  (x, y + 1, 12, 10, C_LCYAN);
        vga12h_border(x, y + 1, 12, 10, C_BLACK);
        vga12h_rect  (x + 1, y + 7, 10, 3, C_GREEN);
        vga12h_rect  (x + 8, y + 3, 2, 2, C_YELLOW);
    } else {                                                // arquivo / texto
        vga12h_rect  (x + 1, y, 10, 12, C_WHITE);
        vga12h_border(x + 1, y, 10, 12, C_DGRAY);
        vga12h_hline (x + 3, y + 4, 6, C_DGRAY);
        vga12h_hline (x + 3, y + 6, 6, C_DGRAY);
        vga12h_hline (x + 3, y + 8, 4, C_DGRAY);
    }
}

static void draw_win_files(int x, int y, int w, int h) {
    body_fill(x, y, w, h);
    int vis, sbx, sby, sbh; fx_geom(w, h, &vis, &sbx, &sby, &sbh);
    int max = fexp.entry_count - vis; if (max < 0) max = 0;
    if (fexp.scroll > max) fexp.scroll = max;
    if (fexp.scroll < 0)   fexp.scroll = 0;

    // Cada pedaco abaixo so e desenhado se cai dentro da area que esta sendo repintada
    // (rd_*): quando so uma linha muda, o resto nem e tocado.

    // ---- Caminho e botoes de unidade ----
    int chx = fx_chips_x(w);
    if (rd_hit(x + UI_PAD, y + FX_PATH_Y, chx - 4 - UI_PAD, UI_FIELD_H)) {
        char path[80]; fexp_dirpath(path, sizeof path);
        ui_field(x + UI_PAD, y + FX_PATH_Y, chx - 4 - UI_PAD, UI_FIELD_H);
        vga12h_rect  (x + UI_PAD + 5, y + FX_PATH_Y + 4, 8, 3, C_BROWN);       // pastinha do campo
        vga12h_rect  (x + UI_PAD + 5, y + FX_PATH_Y + 6, 12, 7, C_YELLOW);
        vga12h_border(x + UI_PAD + 5, y + FX_PATH_Y + 6, 12, 7, C_BROWN);
        vga12h_text_tr(x + UI_PAD + 22, y + FX_PATH_Y + 3, path, C_BLACK);
    }
    for (int i = 0; i < vfs_drive_count(); i++) {
        int bx = x + chx + i * (FX_CHIP_W + 2);
        if (!rd_hit(bx, y + FX_PATH_Y, FX_CHIP_W, UI_FIELD_H)) continue;
        char lt = vfs_drive_letter(i);
        char lab[3] = { lt, ':', 0 };
        ui_button(bx, y + FX_PATH_Y, FX_CHIP_W, UI_FIELD_H, lab, lt == fexp.drive);
    }

    // ---- Lista ----
    int lw = w - 2 * UI_PAD, lh = h - FX_LIST_TOP - FX_STATUS_H - 6;
    int ix = x + UI_PAD + 2, iw = lw - 4 - UI_SB_W;               // area das linhas (sem a rolagem)
    if (rd_hit(x + UI_PAD, y + FX_LIST_TOP, lw, lh)) {
        ui_field(x + UI_PAD, y + FX_LIST_TOP, lw, lh);
        if (rd_hit(ix, y + FX_LIST_TOP + 2, iw, FX_HDR_H)) {
            ui_button(ix, y + FX_LIST_TOP + 2, FX_COL2 - 2, FX_HDR_H, "Nome", 0);
            ui_button(ix + FX_COL2 - 2, y + FX_LIST_TOP + 2, iw - FX_COL2 + 2, FX_HDR_H, "Tipo", 0);
        }
        for (int i = 0; i < vis && fexp.scroll + i < fexp.entry_count; i++) {
            int idx = fexp.scroll + i;
            int py = y + FX_ROWS_Y + i * UI_ROW_H;
            if (!rd_hit(ix, py, iw, UI_ROW_H)) continue;
            int sel = (idx == fexp.selected);
            uint8_t fg = sel ? C_WHITE : C_BLACK;
            uint8_t bg = sel ? UI_ACCENT : UI_FIELD;
            if (sel) vga12h_rect(ix, py, iw, UI_ROW_H, bg);   // a nao selecionada ja tem o fundo do campo
            fx_icon(ix + 3, py + 1, idx);
            char line[16]; int pos = 0;
            for (const char *n = fexp.names[idx]; *n && pos < 8; ) line[pos++] = *n++;
            if (fexp.ext[idx][0]) {
                line[pos++] = '.';
                for (const char *e = fexp.ext[idx]; *e && pos < 12; ) line[pos++] = *e++;
            }
            line[pos] = 0;
            vga12h_text_tr(ix + 20, py + 1, line, fg);
            vga12h_text_tr(ix + FX_COL2 + 2, py + 1, fx_type_name(idx), fg);
        }
        if (fexp.err) vga12h_text_tr(ix + 6, y + FX_ROWS_Y + 4, vfs_strerror(fexp.err), C_RED);
        else if (fexp.entry_count == 0) vga12h_text_tr(ix + 6, y + FX_ROWS_Y + 4, "(pasta vazia)", C_DGRAY);
        if (rd_hit(x + sbx, y + sby, UI_SB_W, sbh))
            ui_scrollbar(x + sbx, y + sby, sbh, fexp.entry_count, vis, fexp.scroll);
    }

    // ---- Barra de estado ----
    int sy = y + h - FX_STATUS_H - 3;
    if (rd_hit(x + 10, sy, 90, FX_STATUS_H)) {
        char st[24]; int sp = dcfg_fmt_int(st, fexp.entry_count);
        const char *tail = fexp.entry_count == 1 ? " item" : " itens";
        for (int k = 0; tail[k]; k++) st[sp++] = tail[k];
        st[sp] = 0;
        ui_status(x + 10, sy, 90, FX_STATUS_H, st);
    }
    if (rd_hit(x + 102, sy, w - 112, FX_STATUS_H)) {
        char sel_txt[24] = "";
        if (fexp.selected >= 0 && fexp.selected < fexp.entry_count) {
            int q = 0, i = fexp.selected;
            for (const char *n = fexp.names[i]; *n && q < 8; ) sel_txt[q++] = *n++;
            if (fexp.ext[i][0]) { sel_txt[q++] = '.'; for (const char *e = fexp.ext[i]; *e && q < 12; ) sel_txt[q++] = *e++; }
            sel_txt[q] = 0;
        }
        ui_status(x + 102, sy, w - 112, FX_STATUS_H, fexp.msg[0] ? fexp.msg : sel_txt);
    }
}

// ----------------------------------------------------------------
// Janela "Sobre"
// ----------------------------------------------------------------
// Logo do Balloon: um balao vermelho com brilho, a ponta amarrada e o barbante, centrado em
// (lx, ly). Fica so aqui: a janela "Sobre" e a de boas-vindas (programs.c) desenham o mesmo.
void balloon_draw_logo(int lx, int ly) {
    ic_disc(lx + 2, ly + 2, 24, TH_SHADOW);
    ic_disc(lx, ly, 24, C_BLACK);
    ic_disc(lx, ly, 23, C_RED);
    ic_disc(lx - 2, ly - 2, 18, C_LRED);
    ic_disc(lx + 3, ly + 2, 17, C_LRED);
    vga12h_rect(lx - 12, ly - 14, 7, 4, C_WHITE);              // brilho
    vga12h_rect(lx - 14, ly - 10, 4, 4, C_WHITE);
    vga12h_hline(lx - 3, ly + 25, 7, C_BLACK);                 // nozinho
    vga12h_hline(lx - 2, ly + 26, 5, C_BLACK);
    vga12h_vline(lx, ly + 27, 14, C_DGRAY);                    // barbante
}

static void draw_about_content(int x, int y, int w, int h) {
    body_fill(x, y, w, h);

    balloon_draw_logo(x + 40, y + 40);

    int tx = x + 84;
    vga12h_text_tr(tx,     y + 11, "Balloon", UI_TEXT);
    vga12h_text_tr(tx + 1, y + 11, "Balloon", UI_TEXT);     // dupla batida = negrito
    ui_label(tx, y + 24, "Interface grafica", UI_DIM);
    ui_hsep(tx, y + 38, w - tx + x - UI_PAD);

    static const char *const key[]  = { "Sistema", "Interface", "Video", "Rede" };
    static const char *const val[]  = { "FreeRootSD/OS v0.8 Pulsar", "Balloon v0.8", "VGA 12h 640x480", "HTTPS com TLS 1.2" };
    for (int i = 0; i < 4; i++) {
        ui_label(tx,      y + 48 + i * 14, key[i], UI_DIM);
        ui_label(tx + 72, y + 48 + i * 14, val[i], UI_TEXT);
    }
}

// ----------------------------------------------------------------
// Interface de rede
// ----------------------------------------------------------------
static const char hexdig[] = "0123456789ABCDEF";

// Escreve um numero 0..255 em decimal e devolve quantos pixels ocupou (3 colunas fixas)
static void gui_dec(int x, int y, uint8_t v, int fg, int bg) {
    char buf[4]; int i = 3; buf[3] = 0;
    if (v == 0) buf[--i] = '0';
    while (v > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    // alinha os numeros a direita dentro das 3 colunas, pra os pontos ficarem alinhados
    vga12h_text_tr(x + 24 - vga12h_textpx(buf + i), y - 1, buf + i, (uint8_t)fg);
}

// "a.b.c.d" a partir de x; devolve o x logo depois do ultimo digito
static int gui_ip(int x, int y, const uint8_t ip[4], int fg, int bg) {
    for (int i = 0; i < 4; i++) {
        gui_dec(x, y, ip[i], fg, bg); x += 24;
        if (i < 3) { vga12h_text_tr(x + 1, y - 1, ".", C_BLACK); x += 8; }
    }
    return x;
}

// "aa:bb:cc:dd:ee:ff" a partir de x
static int gui_mac(int x, int y, const uint8_t mac[6], int fg, int bg) {
    for (int i = 0; i < 6; i++) {
        char hx[3] = { hexdig[mac[i] >> 4], hexdig[mac[i] & 0xF], 0 };
        vga12h_text_tr(x, y - 1, hx, (uint8_t)fg); x += 16;
        if (i < 5) { vga12h_text_tr(x + 1, y - 1, ":", C_BLACK); x += 8; }
    }
    return x;
}

// Uma linha "rotulo  valor-ip" no estilo do painel (valor azul sobre o cinza da janela)
static void gui_ip_row(int x, int y, const char *label, const uint8_t ip[4]) {
    ui_label(x, y, label, UI_TEXT);
    gui_ip(x + 72, y, ip, UI_ACCENT, UI_BG);
}

static int gui_arp_table(int x, int y, int lh, int bg, int max_rows) {
    int found = 0;
    for (int i = 0; i < ARP_TABLE_SIZE; i++) {
        if (!arp_table[i].valid) continue;
        if (found >= max_rows) break;
        int cx = gui_ip(x, y, arp_table[i].ip, C_BLUE, bg);
        vga12h_text_tr(cx, y - 1, "->", C_BLACK); cx += 18;
        gui_mac(cx, y, arp_table[i].mac, C_DGRAY, bg);
        y += lh; found++;
    }
    if (!found) vga12h_text_tr(x, y - 1, "Vazia", C_DGRAY);
    return found ? found : 1;     // linhas ocupadas
}

static void draw_net_content(int x, int y, int w, int h) {
    body_fill(x, y, w, h);
    const int lh = 14, gp = 10;                 // altura de linha; recuo do texto dentro do grupo
    int gx = x + UI_PAD, gw = w - 2 * UI_PAD;
    int up = netdev_present();
    int gy = y + 4;

    // ---- Interface ----
    ui_group(gx, gy, gw, 3 * lh + 22, "Interface");
    int cy = gy + 16, vx = gx + gp + 72;
    ui_label(gx + gp, cy, "Placa", UI_TEXT);
    ui_label(vx, cy, up ? netdev_driver_name() : "nenhuma", up ? UI_ACCENT : UI_DIM);
    cy += lh;
    ui_label(gx + gp, cy, "Estado", UI_TEXT);
    ui_led(vx, cy, up ? C_LGREEN : C_RED);
    ui_label(vx + 14, cy, up ? "ativa" : "inativa", up ? UI_OK : UI_BAD);
    cy += lh;
    ui_label(gx + gp, cy, "MAC", UI_TEXT);
    if (up) { uint8_t mac[6]; netdev_get_mac(mac); gui_mac(vx, cy, mac, UI_ACCENT, UI_BG); }
    else    ui_label(vx, cy, "N/D", UI_DIM);
    gy += 3 * lh + 22 + 6;

    // ---- Enderecos ----
    int nd = dns_server_count();
    int rows = 4 + nd;
    ui_group(gx, gy, gw, rows * lh + 22, "Enderecos IP");
    cy = gy + 16;
    gui_ip_row(gx + gp, cy, "IP",      net_ip);   cy += lh;
    gui_ip_row(gx + gp, cy, "Mascara", net_mask); cy += lh;
    gui_ip_row(gx + gp, cy, "Gateway", net_gw);   cy += lh;
    for (int i = 0; i < nd; i++) { gui_ip_row(gx + gp, cy, i == 0 ? "DNS" : "", dns_server(i)); cy += lh; }
    ui_label(gx + gp, cy, "Origem", UI_TEXT);
    ui_label(vx, cy, dhcp_bound() ? "DHCP" : "configuracao fixa", dhcp_bound() ? UI_OK : UI_DIM);
    gy += rows * lh + 22 + 6;

    // ---- Tabela ARP ----
    int ah = h - (gy - y) - 10;
    if (ah < 30) return;                        // janela pequena demais: sem a tabela
    ui_group(gx, gy, gw, ah, "Tabela ARP");
    ui_field(gx + 8, gy + 16, gw - 16, ah - 24);
    gui_arp_table(gx + 12, gy + 20, lh, UI_FIELD, (ah - 24 - 8) / lh);
}

// ----------------------------------------------------------------
// Editor de Texto Gráfico
// ----------------------------------------------------------------
// ---- Helpers de buffer ----
static int ed_llen(int r) {
    int l = 0; while (ed_lines[r][l]) l++; return l;
}

static void ed_ins_line(int idx) {
    if (ed_nlines >= ED_MAX_LINES) return;
    for (int i = ed_nlines; i > idx; i--)
        for (int j = 0; j <= ED_LINE_LEN; j++)
            ed_lines[i][j] = ed_lines[i-1][j];
    ed_lines[idx][0] = 0;
    ed_nlines++;
}

static void ed_del_line(int idx) {
    for (int i = idx; i < ed_nlines-1; i++)
        for (int j = 0; j <= ED_LINE_LEN; j++)
            ed_lines[i][j] = ed_lines[i+1][j];
    if (ed_nlines > 0) ed_nlines--;
}

static void ed_ensure_vis(int vis) {
    if (ed_row < ed_scroll) ed_scroll = ed_row;
    if (ed_row >= ed_scroll + vis) ed_scroll = ed_row - vis + 1;
    if (ed_scroll < 0) ed_scroll = 0;
}

// Barra de baixo do editor (14 px): nome do arquivo, atalhos e linha:coluna,
// cada um em seu segmento afundado, como nas outras janelas.
static void ed_draw_status(int x, int y, int w, int bg) {
    (void)bg;
    // (os cantos de baixo ficam intactos: ali ficam os riscos de redimensionar da janela)
    vga12h_rect (x, y, w, 6, UI_BG);
    vga12h_rect (x + 10, y + 6, w - 20, 8, UI_BG);
    vga12h_hline(x, y, w, UI_DARK);
    char fname[40]; int fi = 0;
    if (ed_path[0]) {
        int st = 0;                                // mostra so o nome, sem a pasta
        for (int i=0; ed_path[i]; i++) if (ed_path[i]=='/'||ed_path[i]==':') st=i+1;
        for (int i=st; ed_path[i]&&fi<30; i++) fname[fi++]=ed_path[i];
    } else {
        const char *u="Sem titulo"; for(int i=0;u[i];i++) fname[fi++]=u[i];
    }
    if (ed_modified) { fname[fi++]='*'; }
    fname[fi]=0;
    char pos[12]; int pi=0;
    uint8_t r=(uint8_t)(ed_row+1), c=(uint8_t)(ed_col+1);
    if (r>=100) pos[pi++]='0'+r/100; if (r>=10) pos[pi++]='0'+(r/10)%10; pos[pi++]='0'+r%10;
    pos[pi++]=':';
    if (c>=100) pos[pi++]='0'+c/100; if (c>=10) pos[pi++]='0'+(c/10)%10; pos[pi++]='0'+c%10;
    pos[pi]=0;
    const char *hint = ed_ask_save ? "Enter=OK  ESC=Cancelar"
                                   : "^S=Salvar  ^Q=Fechar";
    int hw = w - 116 - 80;                                   // largura da caixa dos atalhos
    if (hw < 8) hw = 8;
    if (vga12h_textpx(hint) + 6 > hw) hint = "";             // janela estreita: sem atalhos, em vez de vazar
    ui_status(x + 10,       y + 1, 104, 12, fname);
    ui_status(x + 116,      y + 1, hw, 12, hint);
    ui_status(x + w - 78,   y + 1, 68, 12, pos);
}

// Barra "Salvar como": o campo branco recebe o nome que o usuario digita
static void ed_draw_ask(int x, int y, int w) {
    vga12h_rect (x, y, w, 6, UI_BG);
    vga12h_rect (x + 10, y + 6, w - 20, 8, UI_BG);
    vga12h_hline(x, y, w, UI_DARK);
    vga12h_text_tr(x + 10, y + 1, "Salvar como:", UI_TEXT);
    int fx = x + 110;
    ui_status(fx, y + 1, 112, 12, "");
    vga12h_rect(fx + 1, y + 2, 110, 10, UI_FIELD);
    vga12h_text_tr(fx + 4, y + 1, ed_ask_buf, UI_TEXT);
    int ax = fx + 4 + vga12h_textpx(ed_ask_buf);
    if (ax < fx + 108) vga12h_vline(ax, y + 3, 9, UI_TEXT);
    if (w >= 416) vga12h_text_tr(x + w - 190, y + 1, "Enter=OK  ESC=Cancelar", UI_DIM);   // so se nao cai em cima do campo
}

// Uma linha de texto do editor (row = indice na tela). O texto sai com fundo opaco, entao so
// a margem e o que sobra a direita recebem o fundo: nada e pintado duas vezes. O texto nunca
// passa da largura do conteudo (janela estreita nao suja a borda).
static void ed_draw_row(int cx, int cy, int cw, int row) {
    int r = ed_scroll + row, ly = cy + row * ED_LH;
    if (r >= ed_nlines) { vga12h_rect(cx, ly, cw, ED_LH, C_WHITE); return; }
    int is_cur = (r == ed_row);
    uint8_t bg = is_cur ? C_LGRAY : C_WHITE;
    int maxc = (cw - 4) / 8; if (maxc < 0) maxc = 0;
    int n = ed_llen(r); if (n > maxc) n = maxc;
    vga12h_rect(cx, ly, cw < 4 ? cw : 4, ED_LH, bg);                    // margem da esquerda
    if (n > 0) {
        char t[ED_LINE_LEN + 1];
        for (int i = 0; i < n; i++) t[i] = ed_lines[r][i];
        t[n] = 0;
        vga12h_mono16(cx + 4, ly, t, C_BLACK, bg);
    }
    int used = 4 + n * 8;
    if (used < cw) vga12h_rect(cx + used, ly, cw - used, ED_LH, bg);    // o que sobra a direita
    if (is_cur) {
        int lx = cx + 4 + ed_col * 8;
        if (lx < cx + cw - 2) vga12h_vline(lx, ly, ED_LH, C_BLACK);     // cursor de texto
    }
}

// A barra de baixo: pergunta de "Salvar como" ou o status normal
static void ed_draw_bar(int cx, int by, int cw) {
    if (ed_ask_save) ed_draw_ask(cx, by, cw);
    else             ed_draw_status(cx, by, cw, C_LGRAY);
}

// Atualiza so o que mudou depois de uma tecla. old_row/old_scroll = como estava antes;
// dirty_from = a partir de qual linha (indice no texto) o conteudo mudou (quebrar/juntar
// linhas); passe um numero enorme se so o texto da linha atual mudou.
//  - rolou: move as linhas que continuam na tela copiando a VRAM e pinta so as que entraram
//  - senao: repinta a linha onde estava o cursor, a nova e as que mudaram
// A barra de baixo (linha:coluna, "*" de alterado) e sempre repintada, e e barata.
static void ed_refresh(int old_row, int old_scroll, int dirty_from) {
    if (ed_win_id < 0 || !windows[ed_win_id].active || windows[ed_win_id].minimized) return;
    Window *w = &windows[ed_win_id];
    int cx = w->x + 1, cy = w->y + TITLEBAR_H + 1;
    int cw = w->w - 2, ch = w->h - TITLEBAR_H - 2;
    int vis = (ch - 14) / ED_LH;

    cursor_erase();
    int all = 0, new_lo = 0, new_hi = 0;
    int ds = ed_scroll - old_scroll, ad = ds < 0 ? -ds : ds;
    if (ds != 0) {
        if (ad < vis && win_exposed(ed_win_id)) {
            vga12h_scroll_v(cx, cy, cw, vis * ED_LH, -ds * ED_LH);
            if (ds > 0) { new_lo = vis - ad; new_hi = vis; }
            else        { new_lo = 0;        new_hi = ad;  }
        } else all = 1;
    }
    for (int row = 0; row < vis; row++) {
        int r = ed_scroll + row;
        if (all || (row >= new_lo && row < new_hi) || r == ed_row || r == old_row || r >= dirty_from)
            ed_draw_row(cx, cy, cw, row);
    }
    ed_draw_bar(cx, cy + ch - 14, cw);
    cursor_draw(mouse_x(), mouse_y());
}

// So a linha atual e a barra mudaram (digitou, apagou, Home/End, Salvar...)
static void ed_redraw_only(void) { ed_refresh(ed_row, ed_scroll, 1 << 30); }

static void draw_editor_content(int x, int y, int w, int h) {
    int vis = (h - 14) / ED_LH;
    for (int row = 0; row < vis; row++) ed_draw_row(x, y, w, row);
    int used = vis * ED_LH;
    if (used < h - 14) vga12h_rect(x, y + used, w, h - 14 - used, C_WHITE);   // sobra de altura
    // Cantos de baixo (os riscos de redimensionar ficam aqui); o resto da faixa a barra pinta
    vga12h_rect(x,         y + h - 8, 10, 8, UI_BG);
    vga12h_rect(x + w - 10, y + h - 8, 10, 8, UI_BG);
    ed_draw_bar(x, y + h - 14, w);
}

static void ed_do_save(void) {
    if (!ed_path[0]) { ed_ask_save=1; ed_ask_buf[0]=0; ed_ask_len=0; return; }
    // Flatten buffer
    uint32_t pos = 0;
    for (int r=0; r<ed_nlines; r++) {
        int l=ed_llen(r);
        for (int j=0;j<l&&pos<(uint32_t)sizeof(ed_save_buf)-2;j++)
            ed_save_buf[pos++]=ed_lines[r][j];
        if (pos<(uint32_t)sizeof(ed_save_buf)-1) ed_save_buf[pos++]='\n';
    }
    ed_save_buf[pos]=0;
    if (vfs_save(ed_path, ed_save_buf, pos) == 0)
        ed_modified = 0;               // se falhou continua marcado como alterado
}

// Carrega um texto que ja esta na memoria (sem passar pelo disco)
static void ed_set_text(const char *data) {
    ed_nlines=1; ed_row=0; ed_col=0; ed_scroll=0;
    ed_lines[0][0]=0;
    int l=0;
    while (*data) {
        if (*data=='\n'||*data=='\r') {                   // quebra de linha: abre a proxima linha
            if (ed_nlines < ED_MAX_LINES) { l = ed_nlines++; ed_lines[l][0]=0; }
            if (*data=='\r'&&*(data+1)=='\n') data++;
        } else if (ed_llen(l)<ED_LINE_LEN) {
            int len=ed_llen(l);
            ed_lines[l][len]=(char)*data;
            ed_lines[l][len+1]=0;
        }
        data++;
    }
    if (ed_nlines==0) ed_nlines=1;
}

static void ed_load(const char *path) {
    const uint8_t *raw; uint32_t rsize; void *rel;
    if (vfs_load(path, &raw, &rsize, &rel) < 0) { ed_nlines=1; ed_row=0; ed_col=0; ed_scroll=0; ed_lines[0][0]=0; return; }
    ed_set_text((const char *)raw);             // sempre termina em '\0'
    vfs_release(rel);
}

static void ed_open(int win_id, const char *path) {
    ed_win_id  = win_id;
    ed_modified= 0;
    ed_ask_save= 0;
    ed_path[0] = 0;
    if (path) { int i=0; for (; path[i] && i<(int)sizeof ed_path-1; i++) ed_path[i]=path[i]; ed_path[i]=0; }
    if (!path && fexp.active && fexp_win_id >= 0) {      // arquivo novo: nasce na pasta do Explorador
        char dp[48]; fexp_dirpath(dp, sizeof dp);
        int i=0; for (; dp[i] && i<(int)sizeof ed_newdir-1; i++) ed_newdir[i]=dp[i]; ed_newdir[i]=0;
    } else ed_newdir[0] = 0;
    if (path && path[0]) ed_load(path);
    else { ed_lines[0][0]=0; ed_nlines=1; ed_row=0; ed_col=0; ed_scroll=0; }
}

static void ed_full_redraw(void) {
    if (ed_win_id<0) return;
    cursor_erase();
    draw_window(ed_win_id);
    cursor_draw(mouse_x(), mouse_y());
}

static void editor_key(int key) {
    // ---- Modo prompt de salvar ----
    if (ed_ask_save) {
        if (key==KEY_ESC) { ed_ask_save=0; ed_redraw_only(); return; }
        if (key=='\r'||key=='\n') {
            if (ed_ask_len>0) {
                // Nome digitado: com "X:" ou "/" vale como esta; senao vai pra pasta do Explorador
                int has_dir = 0;
                for (int i=0;i<ed_ask_len;i++) if (ed_ask_buf[i]==':'||ed_ask_buf[i]=='/') has_dir=1;
                int pi=0;
                if (!has_dir && ed_newdir[0]) {
                    for (int i=0; ed_newdir[i] && pi<(int)sizeof ed_path-2; i++) ed_path[pi++]=ed_newdir[i];
                    if (pi>0 && ed_path[pi-1]!='/') ed_path[pi++]='/';
                }
                for (int i=0;i<ed_ask_len&&pi<(int)sizeof ed_path-1;i++) ed_path[pi++]=ed_ask_buf[i];
                ed_path[pi]=0;
            }
            ed_ask_save=0;
            ed_do_save();
            ed_full_redraw();
            return;
        }
        if ((key=='\b'||key==0x7F)&&ed_ask_len>0) ed_ask_buf[--ed_ask_len]=0;
        else if (key>=32&&key<128&&ed_ask_len<11){ ed_ask_buf[ed_ask_len++]=(char)key; ed_ask_buf[ed_ask_len]=0; }
        ed_redraw_only();
        return;
    }

    // ---- Modo edição normal ----
    Window *w   = &windows[ed_win_id];
    int vis     = (w->h - TITLEBAR_H - 2 - 14) / ED_LH;
    const int orow = ed_row, oscr = ed_scroll;        // como estava, pra repintar so o que mudar

    if (key==KEY_CTRL_S) { ed_do_save(); ed_redraw_only(); return; }
    if (key==KEY_CTRL_Q) { balloon_close(ed_win_id); balloon_redraw(); return; }

    if (key==KEY_UP)   { if(ed_row>0){ed_row--;int l=ed_llen(ed_row);if(ed_col>l)ed_col=l;} ed_ensure_vis(vis);ed_refresh(orow, oscr, 1 << 30);return;}
    if (key==KEY_DOWN) { if(ed_row<ed_nlines-1){ed_row++;int l=ed_llen(ed_row);if(ed_col>l)ed_col=l;} ed_ensure_vis(vis);ed_refresh(orow, oscr, 1 << 30);return;}
    if (key==KEY_LEFT) { if(ed_col>0)ed_col--;else if(ed_row>0){ed_row--;ed_col=ed_llen(ed_row);} ed_ensure_vis(vis);ed_refresh(orow, oscr, 1 << 30);return;}
    if (key==KEY_RIGHT){ int l=ed_llen(ed_row);if(ed_col<l)ed_col++;else if(ed_row<ed_nlines-1){ed_row++;ed_col=0;} ed_ensure_vis(vis);ed_refresh(orow, oscr, 1 << 30);return;}
    if (key==KEY_HOME) { ed_col=0; ed_redraw_only(); return;}
    if (key==KEY_END)  { ed_col=ed_llen(ed_row); ed_redraw_only(); return;}
    if (key==KEY_PGUP) { ed_row-=vis; if(ed_row<0)ed_row=0; ed_col=0; ed_ensure_vis(vis);ed_refresh(orow, oscr, 1 << 30);return;}
    if (key==KEY_PGDN) { ed_row+=vis; if(ed_row>=ed_nlines)ed_row=ed_nlines-1; ed_col=0; ed_ensure_vis(vis);ed_refresh(orow, oscr, 1 << 30);return;}

    if (key=='\r'||key=='\n') {
        // Quebra a linha em ed_col
        char rest[ED_LINE_LEN+1]; int rlen=ed_llen(ed_row)-ed_col;
        for(int i=0;i<rlen;i++) rest[i]=ed_lines[ed_row][ed_col+i]; rest[rlen]=0;
        ed_lines[ed_row][ed_col]=0;
        ed_ins_line(ed_row+1);
        for(int i=0;i<=rlen;i++) ed_lines[ed_row+1][i]=rest[i];
        ed_row++; ed_col=0; ed_modified=1;
        ed_ensure_vis(vis); ed_refresh(orow, oscr, orow); return;       // da linha que quebrou pra baixo
    }

    if (key=='\b'||key==0x7F) {
        if (ed_col>0) {
            int len=ed_llen(ed_row);
            for(int i=ed_col-1;i<len-1;i++) ed_lines[ed_row][i]=ed_lines[ed_row][i+1];
            ed_lines[ed_row][len-1]=0; ed_col--;
            ed_modified=1; ed_redraw_only();
        } else if (ed_row>0) {
            int prev=ed_llen(ed_row-1), cur=ed_llen(ed_row);
            if (prev+cur<=ED_LINE_LEN) {
                for(int i=0;i<cur;i++) ed_lines[ed_row-1][prev+i]=ed_lines[ed_row][i];
                ed_lines[ed_row-1][prev+cur]=0;
                ed_col=prev; ed_del_line(ed_row); ed_row--;
                ed_modified=1; ed_ensure_vis(vis); ed_refresh(orow, oscr, ed_row);
            }
        }
        return;
    }

    if (key==KEY_DEL) {
        int len=ed_llen(ed_row);
        if (ed_col<len) {
            for(int i=ed_col;i<len-1;i++) ed_lines[ed_row][i]=ed_lines[ed_row][i+1];
            ed_lines[ed_row][len-1]=0; ed_modified=1; ed_redraw_only();
        } else if (ed_row<ed_nlines-1) {
            int cur=len, next=ed_llen(ed_row+1);
            if (cur+next<=ED_LINE_LEN) {
                for(int i=0;i<next;i++) ed_lines[ed_row][cur+i]=ed_lines[ed_row+1][i];
                ed_lines[ed_row][cur+next]=0;
                ed_del_line(ed_row+1); ed_modified=1; ed_refresh(orow, oscr, ed_row);
            }
        }
        return;
    }

    // Caractere normal
    if (key>=32&&key<128) {
        int len=ed_llen(ed_row);
        if (len<ED_LINE_LEN) {
            for(int i=len;i>=ed_col;i--) ed_lines[ed_row][i+1]=ed_lines[ed_row][i];
            ed_lines[ed_row][ed_col++]=(char)key;
            ed_modified=1; ed_redraw_only();
        }
    }
}

// ----------------------------------------------------------------
// Botão direito do mouse
// ----------------------------------------------------------------
static void ctx_add(const char *label, int action) {
    if (ctx_nitems >= CTX_MAX_ITEMS) return;
    int i = 0;
    while (label[i] && i < 31) { ctx_items[ctx_nitems].label[i] = label[i]; i++; }
    ctx_items[ctx_nitems].label[i] = 0;
    ctx_items[ctx_nitems].action = action;
    ctx_nitems++;
}

static void ctx_draw(void) {
    int x = ctx_x, y = ctx_y;
    vga12h_rect  (x, y, ctx_w, ctx_h, C_WHITE);
    vga12h_border(x, y, ctx_w, ctx_h, C_BLACK);
    for (int i = 0; i < ctx_nitems; i++) {
        int iy = y + 1 + i * CTX_ITEM_H;
        if (i == ctx_hover) {
            vga12h_rect  (x+1, iy, ctx_w-2, CTX_ITEM_H, TH_SELECT);
            vga12h_text_tr(x+6, iy+1, ctx_items[i].label, C_WHITE);
        } else {
            vga12h_text_tr(x+6, iy+1, ctx_items[i].label, C_BLACK);
        }
    }
}

static int ctx_hit_item(int mx_, int my_) {
    if (!ctx_open) return -1;
    int x = ctx_x, y = ctx_y;
    if (mx_ < x || mx_ >= x+ctx_w || my_ < y || my_ >= y+ctx_h) return -1;
    int idx = (my_ - y - 1) / CTX_ITEM_H;
    return (idx >= 0 && idx < ctx_nitems) ? idx : -1;
}

static void ctx_close(void) {
    if (!ctx_open) return;
    cursor_erase();
    vga12h_restore(ctx_x, ctx_y, ctx_w, ctx_h, ctx_bg_buf);
    ctx_open = 0;
    cursor_draw(mouse_x(), mouse_y());
}

static void ctx_show(int x, int y) {
    ctx_nitems = ctx_nitems; // já preenchido antes de chamar
    ctx_w = CTX_ITEM_W;
    ctx_h = ctx_nitems * CTX_ITEM_H + 2;
    if (x + ctx_w > VGA12_W) x = VGA12_W - ctx_w;
    if (y + ctx_h > VGA12_H) y = VGA12_H - ctx_h;
    ctx_x = x; ctx_y = y;
    ctx_hover = -1;
    cursor_erase();
    vga12h_save(ctx_x, ctx_y, ctx_w, ctx_h, ctx_bg_buf);
    ctx_open = 1;
    ctx_draw();
    cursor_draw(mouse_x(), mouse_y());
}

// Estado do "modo escolher arquivo" do explorador (ativado por "Novo Atalho")
static int fexp_pick_mode = 0;

// Cria um atalho pro arquivo (caminho do VFS) na primeira celula livre da grade
static int desktop_add_shortcut(const char *path) {     // devolve o slot criado (-1 = grade cheia)
    int slot = dicon_find_free_slot();
    if (slot < 0) return -1;   // grade cheia
    int col, row;
    if (!grid_find_free(&col, &row)) return -1;

    dicons[slot].used  = 1;
    dicons[slot].kind  = ICON_KIND_SHORTCUT;
    int i=0; for(;path[i]&&i<(int)sizeof dicons[slot].path-1;i++) dicons[slot].path[i]=path[i]; dicons[slot].path[i]=0;
    dicons[slot].col = col; dicons[slot].row = row;
    path_label(path, dicons[slot].label);

    desktop_icons_save();
    return slot;
}

// ----------------------------------------------------------------
// Repintura parcial do explorador: so a parte que mudou volta pra tela.
// Usa o mesmo layout (FX_*) do desenho e do clique; as coordenadas sao relativas ao conteudo
// da janela. balloon_redraw_rect cuida de janelas por cima/por baixo e do mouse.
// ----------------------------------------------------------------
static int fx_content(int *ox, int *oy, int *cw, int *ch) {
    if (fexp_win_id < 0 || !windows[fexp_win_id].active || windows[fexp_win_id].minimized) return 0;
    const Window *w = &windows[fexp_win_id];
    *ox = w->x + 1; *oy = w->y + TITLEBAR_H + 1;
    *cw = w->w - 2; *ch = w->h - TITLEBAR_H - 2;
    return 1;
}

// Fila de retangulos "sujos" (relativos ao conteudo). fx_inv_* so anotam; fx_flush() pinta tudo
// de uma vez, direto na janela, igual o gterm_redraw_only faz com o terminal: nada de repintar
// o desktop e as outras janelas, e o mouse e apagado/redesenhado uma vez so.
#define FX_MAXDIRTY 8
static int fx_dirty[FX_MAXDIRTY][4];
static int fx_ndirty = 0;

static void fx_inv_rect(int rx, int ry, int rw, int rh) {
    int ox, oy, cw, ch;
    if (!fx_content(&ox, &oy, &cw, &ch) || rw <= 0 || rh <= 0) return;
    for (int i = 0; i < fx_ndirty; i++) {                      // ja coberto por um que esta na fila?
        const int *d = fx_dirty[i];
        if (rx >= d[0] && ry >= d[1] && rx + rw <= d[0] + d[2] && ry + rh <= d[1] + d[3]) return;
    }
    if (fx_ndirty == FX_MAXDIRTY) {                            // fila cheia: pinta o conteudo todo
        fx_dirty[0][0] = 0; fx_dirty[0][1] = 0; fx_dirty[0][2] = cw; fx_dirty[0][3] = ch;
        fx_ndirty = 1;
        return;
    }
    fx_dirty[fx_ndirty][0] = rx; fx_dirty[fx_ndirty][1] = ry;
    fx_dirty[fx_ndirty][2] = rw; fx_dirty[fx_ndirty][3] = rh;
    fx_ndirty++;
}

// A janela id esta toda a vista? (nenhuma janela por cima, nem a barra de menu, nem o dock,
// nenhum menu/dica aberto). So nesse caso da pra pintar direto nela ou rolar o conteudo
// copiando a VRAM; senao a repintura por camadas cuida de tudo.
static int win_exposed(int id) {
    if (dropdown_open >= 0 || ctx_open || dock_tip >= 0) return 0;
    int ax, ay, aw, ah;
    win_area(id, &ax, &ay, &aw, &ah);
    if (ay < MENUBAR_H) return 0;
    if (ax < DOCK_X + DOCK_W && ax + aw > DOCK_X && ay < DOCK_Y + DOCK_H && ay + ah > DOCK_Y) return 0;
    for (int j = id + 1; j < BALLOON_MAX_WINDOWS; j++) {
        if (!windows[j].active) continue;
        int bx, by, bw, bh; win_area(j, &bx, &by, &bw, &bh);
        if (bx < ax + aw && bx + bw > ax && by < ay + ah && by + bh > ay) return 0;
    }
    return 1;
}

static int fx_exposed(void) { return win_exposed(fexp_win_id); }

static void fx_flush(void) {
    if (!fx_ndirty) return;
    int n = fx_ndirty, ox, oy, cw, ch;
    fx_ndirty = 0;
    if (!fx_content(&ox, &oy, &cw, &ch)) return;
    if (!fx_exposed()) {
        for (int i = 0; i < n; i++)
            balloon_redraw_rect(ox + fx_dirty[i][0], oy + fx_dirty[i][1], fx_dirty[i][2], fx_dirty[i][3]);
        return;
    }
    cursor_erase();
    for (int i = 0; i < n; i++) {
        int x = ox + fx_dirty[i][0], y = oy + fx_dirty[i][1], w = fx_dirty[i][2], h = fx_dirty[i][3];
        if (x + w > ox + cw) w = ox + cw - x;                  // nunca sai do conteudo da janela
        if (y + h > oy + ch) h = oy + ch - y;
        if (w <= 0 || h <= 0) continue;
        rd_x0 = x; rd_y0 = y; rd_x1 = x + w; rd_y1 = y + h;
        vga12h_set_clip(x, y, w, h);
        draw_win_files(ox, oy, cw, ch);
    }
    vga12h_clip_reset();
    rd_x0 = 0; rd_y0 = 0; rd_x1 = VGA12_W; rd_y1 = VGA12_H;
    cursor_draw(mouse_x(), mouse_y());
}

static void fx_inv_row(int idx) {                  // uma linha da lista (se estiver visivel)
    int ox, oy, cw, ch, vis;
    if (idx < 0 || !fx_content(&ox, &oy, &cw, &ch)) return;
    fx_geom(cw, ch, &vis, 0, 0, 0);
    int r = idx - fexp.scroll;
    if (r < 0 || r >= vis) return;
    fx_inv_rect(UI_PAD + 2, FX_ROWS_Y + r * UI_ROW_H, cw - 2 * UI_PAD - 4 - UI_SB_W, UI_ROW_H);
}

static void fx_inv_list(void) {                    // dentro da caixa da lista: linhas + barra de rolagem
    int ox, oy, cw, ch;
    if (!fx_content(&ox, &oy, &cw, &ch)) return;
    fx_inv_rect(UI_PAD + 2, FX_LIST_TOP + 2, cw - 2 * UI_PAD - 4, ch - FX_LIST_TOP - FX_STATUS_H - 6 - 4);
}

// A lista rolou de oldscroll pra fexp.scroll (que ja esta com o valor novo). Se da, move as linhas
// que continuam na tela copiando a VRAM e marca so as que entraram + a barra de rolagem.
// Cai na repintura da lista inteira quando: ha retangulos esperando na fila (os pixels deles
// estao velhos e iriam junto na copia), a janela nao esta toda a vista, ou o salto e grande.
static void fx_list_scrolled(int oldscroll) {
    int delta = fexp.scroll - oldscroll;
    if (!delta) return;
    int ox, oy, cw, ch, vis, sbx, sby, sbh;
    if (!fx_content(&ox, &oy, &cw, &ch)) return;
    fx_geom(cw, ch, &vis, &sbx, &sby, &sbh);
    int ad = delta < 0 ? -delta : delta;
    if (fx_ndirty || ad >= vis || !fx_exposed()) { fx_inv_list(); return; }
    int rx = UI_PAD + 2, rw = cw - 2 * UI_PAD - 4 - UI_SB_W;          // area das linhas (sem a rolagem)
    cursor_erase();
    vga12h_scroll_v(ox + rx, oy + FX_ROWS_Y, rw, vis * UI_ROW_H, -delta * UI_ROW_H);
    cursor_draw(mouse_x(), mouse_y());
    if (delta > 0) fx_inv_rect(rx, FX_ROWS_Y + (vis - ad) * UI_ROW_H, rw, ad * UI_ROW_H);   // entraram embaixo
    else           fx_inv_rect(rx, FX_ROWS_Y, rw, ad * UI_ROW_H);                           // entraram em cima
    fx_inv_rect(sbx, sby, UI_SB_W, sbh);                                                     // a barra mudou
}

static void fx_inv_status_sel(void) {              // so o nome do item selecionado, na barra de baixo
    int ox, oy, cw, ch;
    if (!fx_content(&ox, &oy, &cw, &ch)) return;
    fx_inv_rect(102, ch - FX_STATUS_H - 3, cw - 112, FX_STATUS_H);
}

static void fx_inv_below_path(void) {              // lista + barra de estado (a pasta nao mudou, so o conteudo)
    int ox, oy, cw, ch;
    if (!fx_content(&ox, &oy, &cw, &ch)) return;
    fx_inv_rect(0, FX_LIST_TOP, cw, ch - FX_LIST_TOP);
}

static void fx_inv_all(void) {                     // navegou: caminho, botoes, lista e status
    int ox, oy, cw, ch;
    if (fx_content(&ox, &oy, &cw, &ch)) fx_inv_rect(0, 0, cw, ch);
}

// ----------------------------------------------------------------
// Operacoes de arquivo do explorador: copiar/recortar/colar, renomear, nova pasta,
// excluir pasta e abrir arquivos compactados. A parte que mexe no VFS fica em fileops.c;
// aqui so tem tela e cliques.
// ----------------------------------------------------------------
static char fx_clip[96];            // caminho completo do item copiado/recortado ("" = nada)
static int  fx_clip_cut = 0;        // 1 = recortar (o colar move)
static char fx_del_pending[96];     // pasta que ja foi clicada uma vez em "Excluir Pasta"

static int fx_streq(const char *a, const char *b) {         // igualdade sem ligar pra maiuscula
    for (;; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
        if (!x) return 1;
    }
}

// 'p' e o proprio 'dir' ou esta dentro dele?
static int fx_path_in(const char *dir, const char *p) {
    int n = 0; while (dir[n]) n++;
    for (int i = 0; i < n; i++) {
        char x = dir[i], y = p[i];
        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
    }
    return p[n] == 0 || p[n] == '/';
}

// Mensagem na barra de estado (so o pedaco do nome, entao e barato)
static void fx_say(const char *s) {
    int i = 0;
    while (s[i] && i < (int)sizeof fexp.msg - 1) { fexp.msg[i] = s[i]; i++; }
    fexp.msg[i] = 0;
    fx_inv_status_sel();
}

// "Prefixo: motivo do erro"
static void fx_say_err(const char *what, int rc) {
    char b[44]; int i = 0;
    for (; what[i] && i < 20; i++) b[i] = what[i];
    b[i++] = ':'; b[i++] = ' ';
    const char *e = vfs_strerror(rc);
    for (int k = 0; e[k] && i < (int)sizeof b - 1; k++) b[i++] = e[k];
    b[i] = 0;
    fx_say(b);
}

// Seleciona (e traz pra tela) o item com esse nome, se estiver na pasta aberta
static void fx_select_name(const char *base) {
    for (int i = 0; i < fexp.entry_count; i++) {
        char nm[16]; int k = 0;
        for (const char *c = fexp.names[i]; *c && k < 9; ) nm[k++] = *c++;
        if (fexp.ext[i][0]) { nm[k++] = '.'; for (const char *c = fexp.ext[i]; *c && k < 14; ) nm[k++] = *c++; }
        nm[k] = 0;
        if (!fx_streq(nm, base)) continue;
        fexp.selected = i;
        int ox, oy, cw, ch, vis;
        if (fx_content(&ox, &oy, &cw, &ch)) {
            fx_geom(cw, ch, &vis, 0, 0, 0);
            if (i < fexp.scroll) fexp.scroll = i;
            else if (i >= fexp.scroll + vis) fexp.scroll = i - vis + 1;
        }
        return;
    }
}

static void fx_clip_forget(const char *path) {       // apagou/moveu: o que estava copiado deixou de existir
    if (fx_clip[0] && fx_path_in(path, fx_clip)) fx_clip[0] = 0;
}

// Cola o que esta na area de transferencia dentro de 'dir'
static void fx_paste_into(const char *dir) {
    if (!fx_clip[0]) { fx_say("Nada para colar"); return; }
    char out[96];
    char here[96]; fexp_dirpath(here, sizeof here);
    int rc = fo_transfer(fx_clip, dir, fx_clip_cut, out, sizeof out);
    if (rc == VFS_ESAME) { fx_say("Ja esta nessa pasta"); return; }
    if (rc) { fx_say_err("Colar", rc); fexp_load_entries(); fx_inv_below_path(); return; }
    if (fx_clip_cut) fx_clip[0] = 0;                 // recortado cola uma vez so
    fexp_load_entries();
    if (fx_streq(here, dir)) fx_select_name(fo_basename(out));          // colou na pasta aberta: seleciona
    char m[44] = "Colado: "; int i = 8;
    for (const char *c = fo_basename(out); *c && i < (int)sizeof m - 1; ) m[i++] = *c++;
    m[i] = 0;
    fx_say(m);
    fx_inv_below_path();
}

// ---- Janelinha de nome (renomear / nova pasta) ----
#define NB_RENAME 1
#define NB_MKDIR  2
#define NB_W      260
#define NB_H      96
#define NB_MAXLEN 12
static int         nb_win_id = -1;
static int         nb_mode = 0, nb_len = 0;
static char        nb_buf[NB_MAXLEN + 2];      // o que foi digitado (NOME.EXT)
static char        nb_target[96];              // renomear: caminho do item; nova pasta: pasta onde criar
static const char *nb_err = 0;

static void nb_btn_pos(int w, int h, int *okx, int *cx, int *by) {
    *cx = w - UI_PAD - 64; *okx = *cx - 8 - 64; *by = h - UI_BTN_H - 6;
}

static void draw_namebox(int x, int y, int w, int h) {
    body_fill(x, y, w, h);
    ui_label(x + UI_PAD, y + 6, nb_mode == NB_MKDIR ? "Nome da nova pasta:" : "Novo nome:", UI_TEXT);
    ui_field(x + UI_PAD, y + 20, w - 2 * UI_PAD, UI_FIELD_H);
    char t[NB_MAXLEN + 3]; int i = 0;
    for (; i < nb_len; i++) t[i] = nb_buf[i];
    t[i++] = '_'; t[i] = 0;                                  // cursor
    vga12h_text_tr(x + UI_PAD + 4, y + 23, t, C_BLACK);
    if (nb_err) ui_label(x + UI_PAD, y + 42, nb_err, UI_BAD);
    int okx, cx, by; nb_btn_pos(w, h, &okx, &cx, &by);
    ui_button(x + okx, y + by, 64, UI_BTN_H, "OK", 0);
    ui_button(x + cx,  y + by, 64, UI_BTN_H, "Cancelar", 0);
}

static void nb_close(void) {
    int w = nb_win_id;
    nb_win_id = -1;
    if (w >= 0) balloon_close(w);
}

static void nb_open(int mode, const char *title, const char *target, const char *initial) {
    if (nb_win_id >= 0 && windows[nb_win_id].active) nb_close();
    nb_mode = mode; nb_err = 0;
    int i = 0; while (target[i] && i < (int)sizeof nb_target - 1) { nb_target[i] = target[i]; i++; } nb_target[i] = 0;
    nb_len = 0;
    while (initial[nb_len] && nb_len < NB_MAXLEN) { nb_buf[nb_len] = initial[nb_len]; nb_len++; }
    nb_buf[nb_len] = 0;
    BalloonWin w = balloon_open(title, (VGA12_W - NB_W) / 2, 170, NB_W, NB_H, draw_namebox);
    if (w != BALLOON_INVALID) nb_win_id = w;
}

// 0 = nome bom; senao o motivo. Aceita so letras, numeros e os simbolos que o 8.3 permite.
static const char *nb_check(const char *n, int is_dir) {
    int len = 0, dot = -1;
    for (; n[len]; len++) {
        char c = n[len];
        if (c == '.') { if (is_dir || dot >= 0 || len == 0) return "Nome invalido"; dot = len; continue; }
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        for (const char *sp = "_-~!#$%&()@^{}'`"; *sp && !ok; sp++) if (*sp == c) ok = 1;
        if (!ok) return "Caractere invalido";
    }
    if (!len) return "Digite um nome";
    int bl = dot < 0 ? len : dot;
    if (bl > 8) return "Nome: ate 8 letras";
    if (dot >= 0 && (len - dot - 1 > 3 || len - dot - 1 < 1)) return "Extensao: 1 a 3 letras";
    return 0;
}

static void nb_commit(void) {
    const char *e = nb_check(nb_buf, nb_mode == NB_MKDIR);
    if (e) { nb_err = e; if (nb_win_id >= 0) redraw_win_area(nb_win_id); return; }
    int rc;
    char keep[NB_MAXLEN + 2]; int i = 0; for (; nb_buf[i]; i++) keep[i] = nb_buf[i]; keep[i] = 0;
    int mode = nb_mode;
    if (mode == NB_RENAME) {
        if (fx_streq(fo_basename(nb_target), keep)) { nb_close(); return; }       // mesmo nome: nada a fazer
        char np[96]; int k = 0, cut = 0;                                     // caminho completo: nome novo na mesma pasta
        for (int q = 0; nb_target[q]; q++) if (nb_target[q] == '/' || nb_target[q] == ':') cut = q + 1;
        for (; k < cut && k < (int)sizeof np - 1; k++) np[k] = nb_target[k];
        for (int q = 0; keep[q] && k < (int)sizeof np - 1; q++) np[k++] = keep[q];
        np[k] = 0;
        rc = vfs_rename(nb_target, np);
    } else {
        char p[96]; int k = 0;
        while (nb_target[k] && k < (int)sizeof p - 2) { p[k] = nb_target[k]; k++; }
        if (k && p[k - 1] != '/') p[k++] = '/';
        for (int q = 0; keep[q] && k < (int)sizeof p - 1; q++) p[k++] = keep[q];
        p[k] = 0;
        rc = vfs_mkdir(p);
    }
    if (rc) { nb_err = vfs_strerror(rc); if (nb_win_id >= 0) redraw_win_area(nb_win_id); return; }
    if (mode == NB_RENAME) fx_clip_forget(nb_target);                       // o item copiado mudou de nome
    nb_close();
    fexp_load_entries();
    fexp.selected = -1;
    fx_select_name(keep);
    fx_say(mode == NB_RENAME ? "Renomeado" : "Pasta criada");
    fx_inv_below_path();
    fx_flush();
}

static void nb_key(int key) {
    if (key == '\n' || key == '\r') { nb_commit(); return; }
    if (key == KEY_ESC)             { nb_close(); return; }
    if (key == '\b') { if (nb_len > 0) nb_buf[--nb_len] = 0; }
    else if (key >= 33 && key <= 126) { if (nb_len < NB_MAXLEN) { nb_buf[nb_len++] = (char)key; nb_buf[nb_len] = 0; } }
    else return;
    nb_err = 0;
    if (nb_win_id >= 0) redraw_win_area(nb_win_id);
}

// Clique dentro da janelinha: 1 = tratado
static int nb_click(int mx_, int my_) {
    if (nb_win_id < 0 || !windows[nb_win_id].active) return 0;
    const Window *w = &windows[nb_win_id];
    int x = w->x + 1, y = w->y + TITLEBAR_H + 1, cw = w->w - 2, ch = w->h - TITLEBAR_H - 2;
    if (mx_ < x || mx_ >= x + cw || my_ < y || my_ >= y + ch) return 0;
    int okx, cx, by; nb_btn_pos(cw, ch, &okx, &cx, &by);
    if (my_ >= y + by && my_ < y + by + UI_BTN_H) {
        if (mx_ >= x + okx && mx_ < x + okx + 64) nb_commit();
        else if (mx_ >= x + cx && mx_ < x + cx + 64) nb_close();
    }
    return 1;
}

// ---- Arquivos compactados (.zip .tar .tgz .gz) ----
// here = 1: extrai na pasta aberta; 0: cria uma pasta com o nome do arquivo (sem sobrescrever nada)
static void fx_extract(int idx, int here) {
    char fp[96], dir[96], dest[96] = "", msg[64];
    fexp_fullpath(idx, fp, sizeof fp);
    fexp_dirpath(dir, sizeof dir);
    int made = 0;
    if (here) {
        int i = 0; while (dir[i] && i < (int)sizeof dest - 1) { dest[i] = dir[i]; i++; } dest[i] = 0;
    } else {
        int rc = fo_make_unique_dir(dir, fexp.names[idx], dest, sizeof dest);
        if (rc) { fx_say_err("Pasta", rc); return; }
        made = 1;
    }
    fx_say("Extraindo...");
    fx_flush();                                       // mostra o aviso antes de travar na extracao
    int rc = fo_extract(fp, dest, msg, sizeof msg);
    if (rc && made) vfs_rmdir(dest);                  // falhou e a pasta ficou vazia: nao deixa lixo
    fexp_load_entries();
    if (made && !rc) fx_select_name(fo_basename(dest));
    fx_say(msg);
    fx_inv_below_path();
}

// Mostra o que tem dentro do arquivo: gera um texto em H: (ou C:) e abre no editor
static void fx_list_archive(int idx) {
    char fp[96]; fexp_fullpath(idx, fp, sizeof fp);
    char *buf = (char *)kmalloc(6144);
    if (!buf) { fx_say("Sem memoria"); return; }
    int hl = 0;
    const char *hd = "Conteudo de ";
    for (; hd[hl]; hl++) buf[hl] = hd[hl];
    for (const char *c = fo_basename(fp); *c; c++) buf[hl++] = *c;
    buf[hl++] = ':'; buf[hl++] = '\n'; buf[hl] = 0;
    fx_say("Lendo...");
    fx_flush();
    fo_list_archive(fp, buf + hl, 6144 - hl);
    int n = 0;
    for (; buf[n]; n++) if (buf[n] == '\t') buf[n] = ' ';   // o editor nao desenha tab direito

    BalloonWin wid = ed_win_id;
    if (wid < 0 || !windows[wid].active) {
        wid = balloon_open("Editor de Texto", 60, 60, 560, 340, draw_editor_content);
        if (wid == BALLOON_INVALID) { kfree(buf); return; }
    }
    ed_open(wid, 0);                                  // editor limpo (sem arquivo: salvar pergunta o nome)
    ed_set_text(buf);                                 // o texto vai direto pra memoria do editor
    kfree(buf);
    bring_to_front_ex(wid, 1);                        // o conteudo mudou: repinta tudo. O Editor pode estar escondido atras de outras janelas
}

static void ctx_execute(int action) {
    int full = 1;                      // 0 = a acao ja repintou so o que mudou
    if (action >= CTX_ADD_BUILTIN_BASE && action < CTX_ADD_BUILTIN_BASE + ICON_COUNT) {
        int bidx = action - CTX_ADD_BUILTIN_BASE;
        if (!builtin_on_desktop(bidx)) {
            int slot = dicon_find_free_slot();
            int col, row;
            if (slot >= 0 && grid_find_free(&col, &row)) {
                dicons[slot].used        = 1;
                dicons[slot].kind        = ICON_KIND_BUILTIN;
                dicons[slot].builtin_idx = bidx;
                dicons[slot].col = col; dicons[slot].row = row;
                int li = 0; const char *lbl = icon_defs[bidx].label;
                for (; lbl[li] && li < 15; li++) dicons[slot].label[li] = lbl[li];
                dicons[slot].label[li] = 0;
                desktop_icons_save();
            }
        }
        balloon_redraw();
        return;
    }
    switch (action) {
        case CTX_OPEN_EDITOR: {
            if (ctx_fexp_idx < 0) break;
            BalloonWin wid = ed_win_id;
            if (wid < 0 || !windows[wid].active) {
                wid = balloon_open("Editor de Texto", 60, 60, 560, 340,
                                   draw_editor_content);
                if (wid == BALLOON_INVALID) break;
            }
            { char fp[64]; fexp_fullpath(ctx_fexp_idx, fp, sizeof fp); ed_open(wid, fp); }
            break;
        }
        case CTX_DELETE_FILE:
            if (ctx_fexp_idx >= 0 && !fexp.is_dir[ctx_fexp_idx]) {
                char fp[64]; fexp_fullpath(ctx_fexp_idx, fp, sizeof fp);
                vfs_remove(fp);
                fx_clip_forget(fp);
                fexp.selected = -1;
                fexp_load_entries();
                fx_inv_below_path();
                full = 0;
            }
            break;
        case CTX_OPEN_DIR:
            if (ctx_fexp_idx >= 0 && fexp_open_dir(ctx_fexp_idx)) { fx_inv_all(); full = 0; }
            else full = 0;
            break;
        case CTX_CLOSE_WIN:
            if (ctx_win_id >= 0) balloon_close(ctx_win_id);
            break;
        case CTX_MIN_WIN:
            if (ctx_win_id >= 0)
                windows[ctx_win_id].minimized = !windows[ctx_win_id].minimized;
            break;
        case CTX_NEW_FILE: {
            BalloonWin wid = balloon_open("Editor de Texto", 60, 60, 560, 340,
                                          draw_editor_content);
            if (wid != BALLOON_INVALID) ed_open(wid, 0);
            break;
        }
        case CTX_REFRESH:
            // Relê a pasta do explorador e repinta so se a lista mudou; sem explorador aberto, repinta tudo
            if (fexp_win_id >= 0 && windows[fexp_win_id].active) {
                if (fexp_reload()) fx_inv_below_path();
                full = 0;
            }
            break;
        case CTX_VIEW_IMAGE:
            if (ctx_fexp_idx >= 0) {
                char fp[64]; fexp_fullpath(ctx_fexp_idx, fp, sizeof fp);
                bmp_view(fp);
            }
            break;
        case CTX_RUN_FILE:
            if (ctx_fexp_idx >= 0 && !fexp.is_dir[ctx_fexp_idx]) {
                char fp[64]; fexp_fullpath(ctx_fexp_idx, fp, sizeof fp);
                run_program_silent(fp);
                fexp_load_entries();   // o programa pode ter alterado arquivos
            }
            break;
        case CTX_NEW_SHORTCUT:
            if (ctx_fexp_idx >= 0 && !fexp.is_dir[ctx_fexp_idx]) {
                // Veio do menu de um arquivo especifico no explorador
                char fp[64]; fexp_fullpath(ctx_fexp_idx, fp, sizeof fp);
                int slot = desktop_add_shortcut(fp);
                if (slot >= 0) { redraw_icon_area(slot); }
                full = 0;
            } else {
                // Veio do menu do desktop vazio — entra em modo de escolha
                icon_open_window(1);   // garante que o Explorador esta aberto
                if (fexp_win_id >= 0) bring_to_front_ex(fexp_win_id, 1);
                fexp_pick_mode = 1;
                full = 0;                          // abrir/trazer a janela ja repinta o que precisa
            }
            break;
        case CTX_COPY:
        case CTX_CUT:
            if (ctx_fexp_idx >= 0) {
                fexp_fullpath(ctx_fexp_idx, fx_clip, sizeof fx_clip);
                fx_clip_cut = (action == CTX_CUT);
                char m[44] = "Copiado: "; int i = 9;
                if (fx_clip_cut) { const char *t = "Recortado: "; i = 0; while (t[i]) { m[i] = t[i]; i++; } }
                for (const char *c = fo_basename(fx_clip); *c && i < (int)sizeof m - 1; ) m[i++] = *c++;
                m[i] = 0;
                fx_say(m);
            }
            full = 0;
            break;
        case CTX_PASTE: {
            char dir[96]; fexp_dirpath(dir, sizeof dir);
            fx_paste_into(dir);
            full = 0;
            break;
        }
        case CTX_PASTE_INTO:
            if (ctx_fexp_idx >= 0 && fexp.is_dir[ctx_fexp_idx]) {
                char dir[96]; fexp_fullpath(ctx_fexp_idx, dir, sizeof dir);
                fx_paste_into(dir);
            }
            full = 0;
            break;
        case CTX_RENAME:
            if (ctx_fexp_idx >= 0) {
                char fp[96], cur[16]; int i = 0;
                fexp_fullpath(ctx_fexp_idx, fp, sizeof fp);
                for (const char *c = fo_basename(fp); *c && i < 12; ) cur[i++] = *c++;
                cur[i] = 0;
                nb_open(NB_RENAME, "Renomear", fp, cur);
            }
            full = 0;
            break;
        case CTX_NEW_FOLDER: {
            char dir[96]; fexp_dirpath(dir, sizeof dir);
            nb_open(NB_MKDIR, "Nova pasta", dir, "");
            full = 0;
            break;
        }
        case CTX_DELETE_DIR:
            if (ctx_fexp_idx >= 0 && fexp.is_dir[ctx_fexp_idx]) {
                char fp[96]; fexp_fullpath(ctx_fexp_idx, fp, sizeof fp);
                if (!fx_streq(fp, fx_del_pending)) {              // primeiro clique: so pede confirmacao
                    int i = 0; while (fp[i] && i < (int)sizeof fx_del_pending - 1) { fx_del_pending[i] = fp[i]; i++; }
                    fx_del_pending[i] = 0;
                    fx_say("Clique de novo p/ confirmar");
                } else {
                    fx_del_pending[0] = 0;
                    int rc = vfs_remove_tree(fp);
                    if (rc) fx_say_err("Excluir", rc);
                    else { fx_clip_forget(fp); fx_say("Pasta excluida"); }
                    fexp.selected = -1;
                    fexp_load_entries();
                    fx_inv_below_path();
                }
            }
            full = 0;
            break;
        case CTX_EXTRACT_DIR:
        case CTX_EXTRACT_HERE:
            if (ctx_fexp_idx >= 0 && !fexp.is_dir[ctx_fexp_idx]) fx_extract(ctx_fexp_idx, action == CTX_EXTRACT_HERE);
            full = 0;
            break;
        case CTX_LIST_ARCH:
            if (ctx_fexp_idx >= 0 && !fexp.is_dir[ctx_fexp_idx]) fx_list_archive(ctx_fexp_idx);
            full = 1;                    // abre/atualiza o Editor: precisa repintar tudo
            break;
        case CTX_DELETE_ICON:
            if (ctx_icon_id >= 0) {
                dicons[ctx_icon_id].used = 0;
                desktop_icons_save();
                icon_selected = -1;
                icon_last_clicked = -1;
            }
            break;
    }
    if (full) { fx_ndirty = 0; balloon_redraw(); }
    else fx_flush();
}

// Monta o menu baseado no que foi clicado
static void ctx_build(int mx_, int my_) {
    ctx_nitems     = 0;
    ctx_fexp_idx   = -1;
    ctx_win_id     = -1;
    ctx_icon_id    = -1;

    // Verifica se está dentro do explorador de arquivos
    if (fexp_win_id >= 0 && windows[fexp_win_id].active) {
        Window *fw = &windows[fexp_win_id];
        int cx = mx_ - (fw->x + 1);
        int cy = my_ - (fw->y + TITLEBAR_H + 1);
        if (cx >= 0 && cx < fw->w-2 && cy >= 0 && cy < fw->h-TITLEBAR_H-2) {
            int real_idx  = fx_row_at(fw->w - 2, fw->h - TITLEBAR_H - 2, cx, cy);
            if (real_idx >= 0) {
                ctx_fexp_idx = real_idx;
                ctx_win_id   = fexp_win_id;
                int dotdot = fexp.is_dir[real_idx] && fexp.names[real_idx][0] == '.';   // a linha ".." (voltar)
                if (fexp.is_dir[real_idx]) {
                    ctx_add("Abrir Diretorio", CTX_OPEN_DIR);
                    if (!dotdot) {
                        if (fx_clip[0]) ctx_add("Colar dentro da pasta", CTX_PASTE_INTO);
                        ctx_add("Copiar",   CTX_COPY);
                        ctx_add("Recortar", CTX_CUT);
                        ctx_add("Renomear", CTX_RENAME);
                        char fpd[96]; fexp_fullpath(real_idx, fpd, sizeof fpd);
                        ctx_add(fx_streq(fpd, fx_del_pending) ? "Confirmar exclusao" : "Excluir Pasta", CTX_DELETE_DIR);
                    }
                } else {
                    int is_bmp = ext_is(fexp.ext[real_idx], "BMP");
                    int is_bin = ext_is(fexp.ext[real_idx], "BIN");
                    int is_cha = ext_is(fexp.ext[real_idx], "CHA");
                    int ak = fo_archive_kind(fexp.ext[real_idx]);
                    if (is_bmp) ctx_add("Abrir Imagem", CTX_VIEW_IMAGE);
                    if (is_bin || is_cha) {
                        ctx_add("Executar",     CTX_RUN_FILE);
                        ctx_add("Criar Atalho", CTX_NEW_SHORTCUT);
                    }
                    if (ak) {
                        ctx_add("Extrair para pasta", CTX_EXTRACT_DIR);
                        ctx_add("Extrair aqui",       CTX_EXTRACT_HERE);
                        if (ak != 3) ctx_add("Ver conteudo", CTX_LIST_ARCH);
                    }
                    ctx_add("Abrir no Editor", CTX_OPEN_EDITOR);
                    if (fx_clip[0]) ctx_add("Colar", CTX_PASTE);
                    ctx_add("Copiar",   CTX_COPY);
                    ctx_add("Recortar", CTX_CUT);
                    ctx_add("Renomear", CTX_RENAME);
                    ctx_add("Excluir Arquivo", CTX_DELETE_FILE);
                }
                ctx_add("Fechar Janela",  CTX_CLOSE_WIN);
                return;
            }
            // Clicou num espaco vazio do explorador: operacoes da pasta aberta
            ctx_win_id = fexp_win_id;
            if (fx_clip[0]) ctx_add("Colar", CTX_PASTE);
            ctx_add("Nova Pasta",    CTX_NEW_FOLDER);
            ctx_add("Atualizar",     CTX_REFRESH);
            ctx_add("Fechar Janela", CTX_CLOSE_WIN);
            return;
        }
    }

    // Verifica se está sobre uma janela qualquer
    for (int i = num_windows-1; i >= 0; i--) {
        if (!windows[i].active) continue;
        Window *w = &windows[i];
        if (mx_ >= w->x && mx_ < w->x+w->w &&
            my_ >= w->y && my_ < w->y+w->h) {
            ctx_win_id = i;
            ctx_add("Fechar Janela",  CTX_CLOSE_WIN);
            ctx_add("Minimizar",      CTX_MIN_WIN);
            return;
        }
    }

    // Verifica se está sobre um ícone do desktop
    for (int i = 0; i < DESKTOP_MAX_ICONS; i++) {
        if (!dicons[i].used) continue;
        if (hit_icon(i, mx_, my_)) {
            ctx_icon_id = i;
            ctx_add("Remover Atalho", CTX_DELETE_ICON);
            return;
        }
    }

    // Desktop
    ctx_add("Novo Arquivo",  CTX_NEW_FILE);
    ctx_add("Novo Atalho",   CTX_NEW_SHORTCUT);
    ctx_add("Atualizar",     CTX_REFRESH);
    for (int b = 0; b < ICON_COUNT; b++) {
        if (builtin_on_desktop(b)) continue;
        char lbl[24]; int li = 0;
        const char *pfx = "Atalho: ";
        for (; pfx[li]; li++) lbl[li] = pfx[li];
        const char *nm = icon_defs[b].label;
        for (int k = 0; nm[k] && li < 23; k++) lbl[li++] = nm[k];
        lbl[li] = 0;
        ctx_add(lbl, CTX_ADD_BUILTIN_BASE + b);
    }
}

// ----------------------------------------------------------------
// Barra de menus
// ----------------------------------------------------------------
static void draw_menubar(void) {
    vga12h_rect (0, 0, VGA12_W, MENUBAR_H - 1, TH_BAR);
    vga12h_hline(0, MENUBAR_H - 1, VGA12_W,    C_BLACK);

    for (int i = 0; menu_items[i].label; i++) {
        uint8_t fg = C_BLACK, bg = TH_BAR;
        if (i == dropdown_open) {
            int iw = vga12h_textpx(menu_items[i].label) + 4;
            vga12h_rect(menu_items[i].x - 2, 0, iw, MENUBAR_H - 1, TH_SELECT);
            fg = C_WHITE; bg = TH_SELECT;
        }
        vga12h_text_tr(menu_items[i].x, 1, menu_items[i].label, fg);
        draw_mnemonic(menu_items[i].x, 1, menu_items[i].label, menu_items[i].mn, fg);
    }

    int rh, rm, rs;
    rtc_get_time(&rh, &rm, &rs);
    char clk[13];
    fmt_time_12h(rh, rm, rs, clk);
    int cx = VGA12_W - vga12h_textpx(clk) - 6;
    vga12h_text_tr(cx, 1, clk, C_BLACK);
}

static void redraw_clock_only(void) {
    int rh, rm, rs;
    rtc_get_time(&rh, &rm, &rs);
    char clk[13];
    fmt_time_12h(rh, rm, rs, clk);
    int cw = vga12h_textpx(clk);
    int cx = VGA12_W - cw - 6;
    int restore = 0;
    if (cur_sx >= 0 && cur_sx + CUR_W > cx - 1 && cur_sx < VGA12_W && cur_sy < MENUBAR_H) {
        cursor_erase();
        restore = 1;
    }
    vga12h_rect  (cx - 1, 0, cw + 7, MENUBAR_H - 1, TH_BAR);
    vga12h_text_tr(cx, 1, clk, C_BLACK);
    if (restore) cursor_draw(mouse_x(), mouse_y());
}

// ----------------------------------------------------------------
// Dropdown
// ----------------------------------------------------------------
static void draw_dropdown(void) {
    if (dropdown_open < 0) return;
    int x, w, h, n; const DDItem *items;
    if (!dd_geom(dropdown_open, &x, &w, &h, &n, &items)) return;

    vga12h_rect  (x + 2, DD_TOP + 2, w, h, TH_SHADOW);        // sombra
    vga12h_rect  (x, DD_TOP, w, h, C_WHITE);
    vga12h_border(x, DD_TOP, w, h, C_BLACK);

    int y = DD_TOP + DD_PAD_TOP;
    for (int i = 0; i < n; i++) {
        if (items[i].sep_before) {
            vga12h_hline(x + 4, y + 3, w - 8, C_DGRAY);
            y += DD_SEP_GAP;
        }
        if (i == dd_sel) {
            vga12h_rect(x + 2, y - 1, w - 4, DD_ROW_H, TH_SELECT);
            vga12h_text_tr(x + 8, y, items[i].label, C_WHITE);
            draw_mnemonic(x + 8, y, items[i].label, items[i].mn, C_WHITE);
        } else {
            vga12h_text_tr(x + 8, y, items[i].label, C_BLACK);
            draw_mnemonic(x + 8, y, items[i].label, items[i].mn, C_BLACK);
        }
        y += DD_ROW_H;
    }
}

// ----------------------------------------------------------------
// Papel de parede
// Nada fica guardado em memoria: o fundo e desenhado na hora, so no pedaco
// que esta sendo repintado. Os degrades usam meio-tom (vga12h_rect_dither),
// que mistura duas cores vizinhas da paleta com uma trama de pontos.
// ----------------------------------------------------------------
#define WP_COUNT 7
static const uint8_t wp_ramp_ocean[]  = { C_BLUE, C_LBLUE, C_CYAN, C_LCYAN };
static const uint8_t wp_ramp_sunset[] = { C_BLUE, C_MAGENTA, C_LRED, C_YELLOW };
static const uint8_t wp_ramp_forest[] = { C_BLACK, C_GREEN, C_LGREEN };
static const uint8_t wp_ramp_night[]  = { C_BLACK, C_BLUE, C_DGRAY };

static int wallpaper = 1;                    // padrao: Oceano

// Degrade vertical ao longo da rampa: cada par de cores vizinhas ocupa uma fatia da
// tela e a mistura vai de 0 a 16. Faixas de linhas com o mesmo nivel viram uma chamada so.
static void draw_wp_gradient(const uint8_t *ramp, int n) {
    const int y0 = MENUBAR_H, hh = VGA12_H - MENUBAR_H;
    const int steps = (n - 1) * 16;          // quantos niveis ao todo
    int prev = 0, ystart = y0;
    for (int y = y0; y <= VGA12_H; y++) {
        int s = (y < VGA12_H) ? (y - y0) * steps / hh : -1;
        if (y < VGA12_H && s == prev) continue;
        // fecha a faixa [ystart, y) com o nivel 'prev'
        if (rd_hit(0, ystart, VGA12_W, y - ystart)) {
            int seg = prev / 16, lvl = prev % 16;
            vga12h_rect_dither(0, ystart, VGA12_W, y - ystart, ramp[seg], ramp[seg + 1], lvl);
        }
        ystart = y; prev = s;
    }
}

static void draw_wallpaper(void) {
    const int y0 = MENUBAR_H, hh = VGA12_H - y0;
    switch (wallpaper) {
    case 1: draw_wp_gradient(wp_ramp_ocean,  4); break;
    case 2: draw_wp_gradient(wp_ramp_sunset, 4); break;
    case 3: draw_wp_gradient(wp_ramp_forest, 3); break;
    case 4: draw_wp_gradient(wp_ramp_night,  3); break;
    case 5:                                     // pontilhado discreto sobre o ciano
        vga12h_rect_dither(0, y0, VGA12_W, hh, C_CYAN, C_LCYAN, 3);
        break;
    case 6:                                     // grade fina a cada 32 pixels
        vga12h_rect(0, y0, VGA12_W, hh, C_CYAN);
        for (int x = 0; x < VGA12_W; x += 32)
            if (rd_hit(x, y0, 1, hh)) vga12h_vline(x, y0, hh, C_LCYAN);
        for (int y = y0 + 16; y < VGA12_H; y += 32)
            if (rd_hit(0, y, VGA12_W, 1)) vga12h_hline(0, y, VGA12_W, C_LCYAN);
        break;
    default:                                    // 0: cor lisa do tema
        vga12h_rect(0, y0, VGA12_W, hh, TH_DESKTOP);
        break;
    }
}

// Guarda a escolha em A:.VAR (um caractere). Se nao existir, fica o padrao.
static void wallpaper_save(void) {
    char c[2] = { (char)('0' + wallpaper), 0 };
    fsd_write(".wallpap", "cfg", c, 1);
}
static void wallpaper_load(void) {
    const char *s = fsd_read(".wallpap", "cfg");
    if (s && s[0] >= '0' && s[0] < '0' + WP_COUNT) wallpaper = s[0] - '0';
}
static void wallpaper_next(void) {
    wallpaper = (wallpaper + 1) % WP_COUNT;
    wallpaper_save();
}

// ----------------------------------------------------------------
// Painel "Aparencia": temas prontos, cores soltas e papel de parede
// ----------------------------------------------------------------
// As listas so tem cores que combinam com o texto por cima (titulo e selecao levam texto
// branco, entao so cores escuras; a barra de menus leva texto preto, so cores claras).
static const uint8_t pn_list_title[] = { C_BLUE, C_GREEN, C_RED, C_MAGENTA, C_BROWN, C_DGRAY, C_BLACK };
static const uint8_t pn_list_bar[]   = { C_WHITE, C_LGRAY, C_LCYAN, C_YELLOW, C_LGREEN, C_PINK };
static const uint8_t pn_list_desk[]  = { C_CYAN, C_BLUE, C_GREEN, C_DGRAY, C_BLACK, C_MAGENTA, C_BROWN, C_LBLUE };
#define PN_NLIST(a) ((int)(sizeof(a) / sizeof((a)[0])))

static const char *const pn_color_name[16] = {
    "Preto", "Azul", "Verde", "Ciano", "Vermelho", "Magenta", "Marrom", "Cinza claro",
    "Cinza escuro", "Azul claro", "Verde claro", "Ciano claro", "Vermelho claro", "Rosa",
    "Amarelo", "Branco"
};
static const char *const pn_wall_name[WP_COUNT] = {
    "Cor lisa", "Oceano", "Por do sol", "Floresta", "Noite", "Pontilhado", "Grade"
};

typedef struct { const char *name; uint8_t title, select, bar, desk; uint8_t wall; } PnTheme;
static const PnTheme pn_themes[] = {
    { "Classico",   C_BLUE,    C_BLUE,    C_WHITE,  C_CYAN,  1 },
    { "Grafite",    C_DGRAY,   C_DGRAY,   C_LGRAY,  C_BLACK, 0 },
    { "Floresta",   C_GREEN,   C_GREEN,   C_LGREEN, C_GREEN, 3 },
    { "Vinho",      C_MAGENTA, C_MAGENTA, C_PINK,   C_MAGENTA, 2 },
    { "Noite",      C_BLUE,    C_BLUE,    C_LGRAY,  C_BLACK, 4 },
    { "Contraste",  C_BLACK,   C_BLACK,   C_WHITE,  C_BLACK, 0 },
};
#define PN_NTHEMES ((int)(sizeof pn_themes / sizeof pn_themes[0]))

static int pn_win_id = -1;
static int pn_sel    = 0;      // linha com o foco do teclado (0..5)
#define PN_ROWS    6
#define PN_BTN_PAD 2           // folga ao redor dos botoes < >

// Disposicao (relativa ao canto da area util)
#define PN_ROW_Y0   10
#define PN_ROW_H    24
#define PN_LBL_X    UI_PAD
#define PN_LEFT_X   126        // botao "<"
#define PN_FIELD_X  148        // campo com a cor/nome
#define PN_FIELD_W  150
#define PN_RIGHT_X  300        // botao ">"
#define PN_ARR_W    20
#define PN_PREV_Y   (PN_ROW_Y0 + PN_ROWS * PN_ROW_H + 6)
#define PN_PREV_H   48
#define PN_BTN_Y    (PN_PREV_Y + PN_PREV_H + 10)
#define PN_BTN_W    84

static int pn_find(const uint8_t *list, int n, uint8_t c) {
    for (int i = 0; i < n; i++) if (list[i] == c) return i;
    return 0;
}

// O painel edita uma copia ("pendente"); so o botao Aplicar (ou Enter) vale de verdade.
static uint8_t pn_title, pn_select, pn_bar, pn_desk;
static int     pn_wall;

static void pn_sync(void) {             // pendente = o que esta valendo agora
    pn_title = th_title_on; pn_select = th_select; pn_bar = th_bar; pn_desk = th_desktop;
    pn_wall = wallpaper;
}

static int pn_dirty(void) {
    return pn_title != th_title_on || pn_select != th_select || pn_bar != th_bar ||
           pn_desk != th_desktop || pn_wall != wallpaper;
}

// Qual tema pronto bate exatamente com o que esta no painel? (-1 = personalizado)
static int pn_current_theme(void) {
    for (int i = 0; i < PN_NTHEMES; i++) {
        const PnTheme *t = &pn_themes[i];
        if (t->title == pn_title && t->select == pn_select && t->bar == pn_bar &&
            t->desk == pn_desk && t->wall == pn_wall) return i;
    }
    return -1;
}

static void theme_save(void) {
    char c[4] = { (char)('A' + th_title_on), (char)('A' + th_select),
                  (char)('A' + th_bar),      (char)('A' + th_desktop) };
    fsd_write(".theme", "cfg", c, 4);
}

static int pn_valid(const uint8_t *list, int n, int c) {
    for (int i = 0; i < n; i++) if (list[i] == c) return 1;
    return 0;
}

static void theme_load(void) {
    const char *s = fsd_read(".theme", "cfg");
    if (!s || !s[0] || !s[1] || !s[2] || !s[3]) return;
    int a = s[0] - 'A', b = s[1] - 'A', c = s[2] - 'A', d = s[3] - 'A';
    if (!pn_valid(pn_list_title, PN_NLIST(pn_list_title), a)) return;     // arquivo estranho: ignora
    if (!pn_valid(pn_list_title, PN_NLIST(pn_list_title), b)) return;
    if (!pn_valid(pn_list_bar,   PN_NLIST(pn_list_bar),   c)) return;
    if (!pn_valid(pn_list_desk,  PN_NLIST(pn_list_desk),  d)) return;
    th_title_on = (uint8_t)a; th_select = (uint8_t)b; th_bar = (uint8_t)c; th_desktop = (uint8_t)d;
}

// Aplicar: o pendente vira o tema de verdade, salva e repinta a tela toda
static void pn_apply(void) {
    if (!pn_dirty()) return;
    th_title_on = pn_title; th_select = pn_select; th_bar = pn_bar; th_desktop = pn_desk;
    wallpaper = pn_wall;
    theme_save();
    wallpaper_save();
    balloon_redraw();
}

static void pn_apply_theme(int i) {
    const PnTheme *t = &pn_themes[i];
    pn_title = t->title; pn_select = t->select; pn_bar = t->bar; pn_desk = t->desk;
    pn_wall = t->wall;
}

// Muda o valor da linha 'row' um passo pra esquerda (-1) ou direita (+1) (so no pendente)
static void pn_step(int row, int dir) {
    int cur;
    switch (row) {
    case 0:
        cur = pn_current_theme();
        if (cur < 0) cur = dir > 0 ? -1 : 0;                 // personalizado: o proximo e o primeiro
        cur = (cur + dir + PN_NTHEMES) % PN_NTHEMES;
        pn_apply_theme(cur);
        break;
    case 1: case 2: {
        uint8_t *p = (row == 1) ? &pn_title : &pn_select;
        int n = PN_NLIST(pn_list_title);
        cur = (pn_find(pn_list_title, n, *p) + dir + n) % n;
        *p = pn_list_title[cur];
        break;
    }
    case 3:
        cur = (pn_find(pn_list_bar, PN_NLIST(pn_list_bar), pn_bar) + dir + PN_NLIST(pn_list_bar)) % PN_NLIST(pn_list_bar);
        pn_bar = pn_list_bar[cur];
        break;
    case 4:
        cur = (pn_find(pn_list_desk, PN_NLIST(pn_list_desk), pn_desk) + dir + PN_NLIST(pn_list_desk)) % PN_NLIST(pn_list_desk);
        pn_desk = pn_list_desk[cur];
        if (pn_wall != 0) pn_wall = 0;                       // a cor lisa so aparece com esse fundo
        break;
    case 5:
        pn_wall = (pn_wall + dir + WP_COUNT) % WP_COUNT;
        break;
    }
    redraw_win_area(pn_win_id);                              // so o painel muda; a tela fica como esta
}

static void pn_reset(void) {            // volta o pendente ao tema Classico (ainda precisa Aplicar)
    pn_apply_theme(0);
    redraw_win_area(pn_win_id);
}

static void pn_row_text(int row, char *out, int cap, uint8_t *swatch) {
    const char *t = "";
    *swatch = 255;
    switch (row) {
    case 0: { int c = pn_current_theme(); t = c >= 0 ? pn_themes[c].name : "Personalizado"; break; }
    case 1: t = pn_color_name[pn_title & 15]; *swatch = pn_title; break;
    case 2: t = pn_color_name[pn_select & 15]; *swatch = pn_select; break;
    case 3: t = pn_color_name[pn_bar & 15];   *swatch = pn_bar;   break;
    case 4: t = pn_color_name[pn_desk & 15];  *swatch = pn_desk;  break;
    case 5: t = pn_wall_name[pn_wall % WP_COUNT]; break;
    }
    int i = 0;
    for (; t[i] && i < cap - 1; i++) out[i] = t[i];
    out[i] = 0;
}

static void draw_panel_content(int x, int y, int w, int h) {
    (void)h;
    body_fill(x, y, w, h);
    static const char *const lbl[PN_ROWS] = {
        "Tema", "Barra de titulo", "Selecao", "Barra de menus", "Cor do fundo liso", "Papel de parede"
    };
    for (int r = 0; r < PN_ROWS; r++) {
        int ry = y + PN_ROW_Y0 + r * PN_ROW_H;
        if (!rd_hit(x, ry, w, PN_ROW_H)) continue;
        int focus = (r == pn_sel);
        int lw = vga12h_textpx(lbl[r]);
        if (focus) {                                          // marca a linha do teclado
            vga12h_rect(x + PN_LBL_X - 2, ry + 1, lw + 4, 14, TH_SELECT);
            vga12h_text_tr(x + PN_LBL_X, ry + 1, lbl[r], C_WHITE);
        } else {
            vga12h_text_tr(x + PN_LBL_X, ry + 1, lbl[r], UI_TEXT);
        }
        ui_button(x + PN_LEFT_X,  ry - 1, PN_ARR_W, UI_FIELD_H + 2, "<", 0);
        ui_button(x + PN_RIGHT_X, ry - 1, PN_ARR_W, UI_FIELD_H + 2, ">", 0);
        ui_field (x + PN_FIELD_X, ry - 1, PN_FIELD_W, UI_FIELD_H + 2);
        char txt[24]; uint8_t sw;
        pn_row_text(r, txt, sizeof txt, &sw);
        int tx = x + PN_FIELD_X + 6;
        if (sw != 255) {                                      // quadradinho com a cor
            vga12h_rect  (x + PN_FIELD_X + 5, ry + 2, 10, 10, sw);
            vga12h_border(x + PN_FIELD_X + 5, ry + 2, 10, 10, C_BLACK);
            tx += 14;
        }
        vga12h_text_tr(tx, ry + 1, txt, UI_TEXT);
    }

    // Previa: uma mini barra de menus, janela e item selecionado com as cores de agora
    int py = y + PN_PREV_Y, pw = w - 2 * UI_PAD, px = x + UI_PAD;
    if (rd_hit(px, py, pw, PN_PREV_H)) {
        vga12h_rect  (px, py, pw, PN_PREV_H, pn_wall == 0 ? pn_desk : C_DGRAY);
        vga12h_rect  (px + 1, py + 1, pw - 2, 14, pn_bar);
        vga12h_text_tr(px + 6, py + 2, "Balloon  File  Edit", C_BLACK);
        vga12h_rect  (px + 12, py + 24, 56, 16, pn_select);                  // icone selecionado
        vga12h_text_tr(px + 18, py + 25, "Icone", C_WHITE);
        vga12h_rect  (px + 150, py + 20, 120, 24, UI_BG);                    // janelinha
        vga12h_rect  (px + 151, py + 21, 118, 8, pn_title);
        vga12h_hline (px + 151, py + 21, 118, title_highlight(pn_title));
        vga12h_border(px + 150, py + 20, 120, 24, C_BLACK);
        vga12h_border(px, py, pw, PN_PREV_H, C_BLACK);
    }

    ui_button(x + UI_PAD,       y + PN_BTN_Y, PN_BTN_W, UI_BTN_H, "Padrao", 0);
    ui_button(x + UI_PAD + PN_BTN_W + 6, y + PN_BTN_Y, PN_BTN_W, UI_BTN_H, "Aplicar", 0);
    ui_label (x + UI_PAD + 2 * PN_BTN_W + 16, y + PN_BTN_Y + 3,
              pn_dirty() ? "Falta aplicar" : "Aplicado", pn_dirty() ? UI_BAD : UI_DIM);
}

// Clique dentro da area util do painel: 1 se tratou
static int pn_click(int mx, int my, int cx, int cy) {
    for (int r = 0; r < PN_ROWS; r++) {
        int ry = cy + PN_ROW_Y0 + r * PN_ROW_H - 1;
        if (my < ry || my >= ry + UI_FIELD_H + 2) continue;
        int hit = 0;
        if (mx >= cx + PN_LEFT_X  && mx < cx + PN_LEFT_X  + PN_ARR_W)           hit = -1;
        else if (mx >= cx + PN_RIGHT_X && mx < cx + PN_RIGHT_X + PN_ARR_W)       hit = 1;
        else if (mx >= cx + PN_FIELD_X && mx < cx + PN_FIELD_X + PN_FIELD_W)     hit = 1;   // clicar no campo avanca
        pn_sel = r;
        if (hit) pn_step(r, hit);
        else     redraw_win_area(pn_win_id);
        return 1;
    }
    if (my >= cy + PN_BTN_Y && my < cy + PN_BTN_Y + UI_BTN_H) {
        if (mx >= cx + UI_PAD && mx < cx + UI_PAD + PN_BTN_W)                          pn_reset();
        else if (mx >= cx + UI_PAD + PN_BTN_W + 6 && mx < cx + UI_PAD + 2 * PN_BTN_W + 6) pn_apply();
        return 1;
    }
    return 1;                                                 // o resto da janela nao faz nada
}

// Teclado com o painel em foco. Devolve 1 se a tecla foi usada.
static int pn_key(int key) {
    if (key == KEY_UP)                       { pn_sel = (pn_sel + PN_ROWS - 1) % PN_ROWS; redraw_win_area(pn_win_id); return 1; }
    if (key == KEY_DOWN || key == '\t')      { pn_sel = (pn_sel + 1) % PN_ROWS;           redraw_win_area(pn_win_id); return 1; }
    if (key == KEY_BACKTAB)                  { pn_sel = (pn_sel + PN_ROWS - 1) % PN_ROWS; redraw_win_area(pn_win_id); return 1; }
    if (key == KEY_LEFT)                     { pn_step(pn_sel, -1); return 1; }
    if (key == KEY_RIGHT || key == ' ')      { pn_step(pn_sel, 1); return 1; }
    if (key == '\n' || key == '\r')          { pn_apply(); return 1; }          // Enter aplica
    if (key == 'r' || key == 'R')            { pn_reset(); return 1; }
    return 0;
}

// ----------------------------------------------------------------
// Desktop
// ----------------------------------------------------------------
static void draw_desktop(void) {
    draw_wallpaper();
    for (int i = 0; i < DESKTOP_MAX_ICONS; i++) {
        if (!dicons[i].used) continue;
        int ix, iy; icon_pos(i, &ix, &iy);
        if (rd_hit(ix - 14, iy - 4, ICON_IMG_W + 28, ICON_TOTAL_H + 8)) draw_icon(i);
    }
}

// ----------------------------------------------------------------
// Titlebar, close box, janela
// ----------------------------------------------------------------
// Cor mais clara da mesma familia, pro brilho no topo da barra de titulo
static uint8_t title_highlight(uint8_t c) {
    static const uint8_t hi[16] = { C_DGRAY, C_LBLUE, C_LGREEN, C_LCYAN, C_LRED, C_PINK, C_YELLOW, C_WHITE,
                                    C_LGRAY, C_LBLUE, C_LGREEN, C_LCYAN, C_LRED, C_PINK, C_YELLOW, C_WHITE };
    return hi[c & 15];
}

static void draw_titlebar(int x, int y, int w, int active) {
    vga12h_rect (x + 1, y + 1, w - 2, TITLEBAR_H - 1, active ? TH_TITLE_ON : TH_TITLE_OFF);
    vga12h_hline(x + 1, y + 1, w - 2, active ? title_highlight(th_title_on) : C_WHITE);    // brilho no topo
}

// Botoes da janela: relevo cinza com um simbolo preto
static void draw_closebox(int x, int y) {
    draw_bevel(x, y, CLOSEBOX_SZ, CLOSEBOX_SZ, 1);
    for (int d = 0; d < 5; d++) {                       // "x"
        vga12h_pixel(x + 3 + d, y + 3 + d, C_BLACK);
        vga12h_pixel(x + 7 - d, y + 3 + d, C_BLACK);
    }
}

static void draw_minbox(int x, int y) {
    draw_bevel(x, y, MINBOX_SZ, MINBOX_SZ, 1);
    vga12h_hline(x + 3, y + 7, MINBOX_SZ - 6, C_BLACK);  // "_"
    vga12h_hline(x + 3, y + 8, MINBOX_SZ - 6, C_BLACK);
}

static void draw_maxbox(int x, int y) {
    draw_bevel(x, y, MAXBOX_SZ, MAXBOX_SZ, 1);
    vga12h_border(x + 3, y + 3, MAXBOX_SZ - 6, MAXBOX_SZ - 6, C_BLACK);   // quadrado
    vga12h_hline (x + 3, y + 4, MAXBOX_SZ - 6, C_BLACK);                  // barra de titulo
}

// Titulo centralizado entre os botoes e a borda; se nao couber, corta e poe ".."
static void draw_title_text(const Window *w, int x, int y, int ww, uint8_t fg, uint8_t bg) {
    int left  = x + 4 + MAXBOX_OFF + MAXBOX_SZ + 6;
    int maxpx = x + ww - 6 - left;
    if (maxpx <= 0) return;
    char buf[32]; int n = 0;
    while (w->title[n] && n < 31) { buf[n] = w->title[n]; n++; buf[n] = 0; if (vga12h_textpx(buf) > maxpx) { n--; break; } }
    if (w->title[n] && n >= 3) { buf[n - 1] = '.'; buf[n - 2] = '.'; }
    buf[n] = 0;
    int tx = x + (ww - vga12h_textpx(buf)) / 2;
    if (tx < left) tx = left;
    vga12h_text_tr(tx, y + TITLEBAR_H / 2 - 5, buf, fg);
}

// Sombra so nas duas faixas visiveis (direita e embaixo), sem pintar a janela inteira
static void draw_shadow(int x, int y, int ww, int wh) {
    vga12h_rect(x + ww,         y + SHADOW_SZ, SHADOW_SZ, wh, TH_SHADOW);
    vga12h_rect(x + SHADOW_SZ,  y + wh,        ww,        SHADOW_SZ, TH_SHADOW);
}

static void draw_window(int i) {
    Window *w = &windows[i];
    if (!w->active) return;
    int x = w->x, y = w->y, ww = w->w, wh = w->h;
    int focus = (i == num_windows - 1);            // a de cima e a que esta em foco
    uint8_t tfg = focus ? C_WHITE : C_DGRAY;
    uint8_t tbg = focus ? TH_TITLE_ON : TH_TITLE_OFF;
    int cb_y = y + (TITLEBAR_H - CLOSEBOX_SZ) / 2 + 1;

    if (w->minimized) {
        // Minimizado: so a barra de titulo
        draw_shadow  (x, y, ww, TITLEBAR_H);
        draw_titlebar(x, y, ww, focus);
        draw_closebox(x + 4, cb_y);
        draw_minbox  (x + 4 + MINBOX_OFF, cb_y);
        draw_maxbox  (x + 4 + MAXBOX_OFF, cb_y);
        draw_title_text(w, x, y, ww, tfg, tbg);
        vga12h_border(x, y, ww, TITLEBAR_H, C_BLACK);
        return;
    }

    // Normal: janela completa
    draw_shadow  (x, y, ww, wh);
    // Terminal e editor cobrem o corpo inteiro com as cores deles; pintar UI_BG antes seria
    // jogar fora. Nas demais, o fundo e pintado aqui e o conteudo nao repete (body_ready).
    int own_body = (w->draw_fn == draw_gterm_content || w->draw_fn == draw_editor_content);
    if (!own_body) vga12h_rect(x + 1, y + TITLEBAR_H + 1, ww - 2, wh - TITLEBAR_H - 2, UI_BG);
    draw_titlebar(x, y, ww, focus);

    draw_closebox(x + 4, cb_y);
    draw_minbox  (x + 4 + MINBOX_OFF, cb_y);
    draw_maxbox  (x + 4 + MAXBOX_OFF, cb_y);
    draw_title_text(w, x, y, ww, tfg, tbg);

    vga12h_border(x, y, ww, wh, C_BLACK);
    vga12h_hline (x + 1, y + TITLEBAR_H, ww - 2, C_BLACK);

    if (w->draw_fn) {
        body_ready = !own_body;
        w->draw_fn(x + 1, y + TITLEBAR_H + 1, ww - 2, wh - TITLEBAR_H - 2);
        body_ready = 0;
    }

    // Cantos de redimensionar: tres riscos diagonais em cada canto de baixo (o layout das
    // janelas deixa essa quina livre: 10 px de margem nos lados e embaixo)
    {
        int rx = x + ww - 2, lx = x + 1, by = y + wh - 2;
        for (int k = 3; k <= 7; k += 2)
            for (int t = 0; t <= k; t++) {
                vga12h_pixel(rx - t, by - (k - t), C_DGRAY);
                vga12h_pixel(lx + t, by - (k - t), C_DGRAY);
            }
    }
}

// ----------------------------------------------------------------
// VBlank + redraw
// ----------------------------------------------------------------
// Em placas Intel ligadas por HDMI o bit de retraco da porta 0x3DA pode nunca mudar, e esperar
// sem limite trava o desktop inteiro. Por isso cada espera tem um teto de tentativas
// (uns 50 ms no pior caso) e, se estourar, seguimos em frente sem sincronizar.
static inline void wait_vblank(void) {
    int n = 60000;
    while ( (inb(0x3DA) & 0x08) && --n > 0) {}
    n = 60000;
    while (!(inb(0x3DA) & 0x08) && --n > 0) {}
}

// Area (com sombra) que a janela i ocupa na tela
static void win_area(int i, int *x, int *y, int *w, int *h) {
    const Window *wd = &windows[i];
    *x = wd->x; *y = wd->y;
    *w = wd->w + SHADOW_SZ;
    *h = (wd->minimized ? TITLEBAR_H : wd->h) + SHADOW_SZ;
}

// Repinta so um retangulo da tela: desktop, janelas (de baixo pra cima), menus e dock,
// tudo recortado nele. Bem mais barato do que repintar a tela inteira a cada clique, e
// sem o "piscar" no resto da tela. O mouse so e apagado/redesenhado se estiver la dentro.
void balloon_redraw_rect(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > VGA12_W) w = VGA12_W - x;
    if (y + h > VGA12_H) h = VGA12_H - y;
    if (w <= 0 || h <= 0) return;

    if (w * h > 60000) wait_vblank();           // so vale esperar o retraco em areas grandes

    rd_x0 = x; rd_y0 = y; rd_x1 = x + w; rd_y1 = y + h;
    int cur_in = (cur_sx >= 0) && rd_hit(cur_sx, cur_sy, CUR_W, CUR_H);
    if (cur_in) cursor_erase();
    vga12h_set_clip(x, y, w, h);

    // Oclusao: se uma janela (opaca) cobre o retangulo inteiro, o que esta embaixo dela
    // (fundo, icones, barra de menu e as janelas de baixo) nao aparece. Pula toda essa pintura:
    // so a janela e as que estao por cima dela sao repintadas.
    int first = 0, covered = 0;
    for (int i = BALLOON_MAX_WINDOWS - 1; i >= 0; i--) {
        if (!windows[i].active) continue;
        int cw = windows[i].w, ch = windows[i].minimized ? TITLEBAR_H : windows[i].h;
        if (x >= windows[i].x && y >= windows[i].y &&
            x + w <= windows[i].x + cw && y + h <= windows[i].y + ch) { first = i; covered = 1; break; }
    }
    if (!covered) {                           // nada cobre tudo: pinta o fundo como antes
        draw_desktop();
        if (rd_hit(0, 0, VGA12_W, MENUBAR_H)) draw_menubar();
    }
    for (int i = first; i < BALLOON_MAX_WINDOWS; i++) {
        if (!windows[i].active) continue;
        int wx, wy, ww, wh; win_area(i, &wx, &wy, &ww, &wh);
        if (rd_hit(wx, wy, ww, wh)) draw_window(i);
    }
    if (dropdown_open >= 0) {
        int dx, dw, dh, dn; const DDItem *di;
        if (dd_geom(dropdown_open, &dx, &dw, &dh, &dn, &di) && rd_hit(dx, DD_TOP, dw + 2, dh + 2))
            draw_dropdown();
    }
    if (rd_hit(DOCK_X, DOCK_Y, DOCK_W, DOCK_H)) draw_dock();
    draw_dock_tip();

    vga12h_clip_reset();
    rd_x0 = 0; rd_y0 = 0; rd_x1 = VGA12_W; rd_y1 = VGA12_H;
    if (cur_sx < 0 || cur_in) cursor_draw(mouse_x(), mouse_y());
}

void balloon_redraw(void) {
    balloon_redraw_rect(0, 0, VGA12_W, VGA12_H);
}

// Depois de mover/redimensionar: repinta so o que a janela deixou de cobrir (a area antiga
// menos a nova, em ate 4 faixas). A area nova e repintada inteira logo em seguida pelo
// chamador, entao a parte que as duas dividem nao precisa ser pintada duas vezes.
static void redraw_exposed(int ox, int oy, int ow, int oh, int nx, int ny, int nw, int nh) {
    int ix0 = ox > nx ? ox : nx,           iy0 = oy > ny ? oy : ny;
    int ix1 = ox + ow < nx + nw ? ox + ow : nx + nw;
    int iy1 = oy + oh < ny + nh ? oy + oh : ny + nh;
    if (ix0 >= ix1 || iy0 >= iy1) { balloon_redraw_rect(ox, oy, ow, oh); return; }   // nao se tocam
    if (iy0 > oy)           balloon_redraw_rect(ox,  oy,  ow,      iy0 - oy);          // faixa de cima
    if (iy1 < oy + oh)      balloon_redraw_rect(ox,  iy1, ow,      oy + oh - iy1);     // faixa de baixo
    if (ix0 > ox)           balloon_redraw_rect(ox,  iy0, ix0 - ox, iy1 - iy0);        // esquerda
    if (ix1 < ox + ow)      balloon_redraw_rect(ix1, iy0, ox + ow - ix1, iy1 - iy0);   // direita
}

// Atalhos de repintura parcial
static void redraw_win_area(int i) {
    int x, y, w, h; win_area(i, &x, &y, &w, &h);
    balloon_redraw_rect(x, y, w, h);
}
static void redraw_titlebar_of(int i) {            // so a barra de titulo (mudou o foco)
    if (i < 0 || i >= num_windows || !windows[i].active) return;
    balloon_redraw_rect(windows[i].x, windows[i].y, windows[i].w + SHADOW_SZ, TITLEBAR_H + 1);
}
static void redraw_dock_icon(int i) {            // so a faixa de um icone (botao + indicador)
    if (i < 0) return;
    balloon_redraw_rect(dock_icon_x(i) - 3, DOCK_Y + 1, DOCK_ICON_W + 6, DOCK_H - 2);
}
static void redraw_menu_area(int menu) {          // barra + dropdown do menu indicado
    balloon_redraw_rect(0, 0, VGA12_W, MENUBAR_H);
    if (menu < 0) return;
    int x, w, h, n; const DDItem *it;
    if (dd_geom(menu, &x, &w, &h, &n, &it)) balloon_redraw_rect(x, DD_TOP, w + 2, h + 2);
}
static void redraw_icon_area(int di) {
    if (di < 0 || di >= DESKTOP_MAX_ICONS || !dicons[di].used) return;
    int ix, iy; icon_pos(di, &ix, &iy);
    balloon_redraw_rect(ix - 14, iy - 4, ICON_IMG_W + 28, ICON_TOTAL_H + 8);
}

// ----------------------------------------------------------------
// API pública
// ----------------------------------------------------------------
void balloon_init(void) {
    cur_sx = cur_sy = -1;                  // cursor nao esta na tela (a gaveta de fundo do vga12h nao vale mais)
    for (int i = 0; i < BALLOON_MAX_WINDOWS; i++)
        windows[i].active = 0;
    num_windows      = 0;
    dropdown_open    = -1;
    icon_selected    = -1;
    icon_last_clicked = -1;
    icon_press_id    = -1;
    icon_dragging    = 0;
    desktop_icons_load();
    wallpaper_load();
    theme_load();
    gt_win_id        = -1;
    fexp_win_id      = -1;
    nb_win_id        = -1;
    mouse_init();
    balloon_redraw();
}

// Menor tamanho que cada tipo de janela aguenta sem o conteudo se embolar (lista sem linhas,
// terminal com 3 colunas...). Janelas de conteudo fixo (minas, rede, sobre, dialogos) nao
// encolhem abaixo do tamanho em que abriram. Nunca passa do tamanho atual da janela.
static void win_min_for(BalloonDraw fn, int w, int h, int *mw, int *mh) {
    int fw = w, fh = h;                                   // padrao: fica como abriu
    if (fn == draw_gterm_content) {
        fw = 2 * GT_PAD + 24 * 8 + 12;                    // 24 colunas + barra de rolagem
        fh = TITLEBAR_H + 2 + 2 * GT_PAD_V + 4 * GT_LH;   // 4 linhas
    } else if (fn == draw_win_files) {
        fw = 300;                                         // chips de unidade + caminho + status
        fh = TITLEBAR_H + 2 + FX_ROWS_Y + 4 * UI_ROW_H + FX_STATUS_H + UI_PAD;
    } else if (fn == draw_editor_content) {
        fw = 260;
        fh = TITLEBAR_H + 2 + 14 + 4 * ED_LH;             // faixa de baixo + 4 linhas de texto
    } else if (fn == draw_browser_win) {
        fw = 360;
        fh = TITLEBAR_H + 2 + 120;
    }
    if (fw < WIN_MIN_W) fw = WIN_MIN_W;
    if (fh < WIN_MIN_H) fh = WIN_MIN_H;
    *mw = fw < w ? fw : w;
    *mh = fh < h ? fh : h;
}

BalloonWin balloon_open(const char *title, int x, int y, int w, int h,
                        BalloonDraw draw_fn) {
    if (num_windows >= BALLOON_MAX_WINDOWS) return BALLOON_INVALID;
    /* Garante que a janela caiba inteira na tela (640x480, com barra de menus em y=0..13) */
    if (x < 0) x = 0;
    if (x + w > VGA12_W) x = VGA12_W - w;
    if (y + h > DOCK_Y - 2) y = DOCK_Y - 2 - h;       // nao nasce por baixo da dock
    if (y < MENUBAR_H) y = MENUBAR_H;                 // janela muito alta: prefere ficar sob a barra
    int i = num_windows;
    windows[i].active  = 1;
    windows[i].x = x; windows[i].y = y;
    windows[i].w = w; windows[i].h = h;
    windows[i].draw_fn = draw_fn;
    win_min_for(draw_fn, w, h, &windows[i].min_w, &windows[i].min_h);
    int j = 0;
    while (title[j] && j < 31) { windows[i].title[j] = title[j]; j++; }
    windows[i].title[j] = '\0';
    num_windows++;
    sound_note_on(0, 784, 15, SOUND_PIANO);
    redraw_titlebar_of(i - 1);          // a janela que tinha o foco perde o destaque
    redraw_win_area(i);
    redraw_dock_icon(dock_icon_of(title));
    return i;
}

void balloon_close(BalloonWin id) {
    if (id < 0 || id >= num_windows || !windows[id].active) return;

    if (gt_win_id   == id) gt_win_id   = -1;
    if (fexp_win_id == id) fexp_win_id = -1;
    if (drag_id     == id) drag_id     = -1;  // ← volta aqui
    if (br_win_id   == id) br_win_id = -1;
    if (ed_win_id == id)   ed_win_id = -1;
    if (nb_win_id == id)   nb_win_id = -1;
    if (ms_win_id == id)   ms_win_id = -1;     // sem isso o indice ficava "preso" e a proxima janela
    if (sn_win_id == id)   sn_win_id = -1;     // naquela posicao recebia as teclas do jogo (a M virava
    if (pn_win_id == id)   pn_win_id = -1;     // Campo Minado em qualquer janela)

    int cx, cy, cw, ch; win_area(id, &cx, &cy, &cw, &ch);   // onde ela estava

    // Remove mantendo a ordem das outras (antes a de cima era jogada pro lugar da fechada,
    // o que embaralhava quem fica na frente de quem)
    int dic = dock_icon_of(windows[id].title);
    for (int k = id; k < num_windows - 1; k++) windows[k] = windows[k + 1];
    windows[num_windows - 1].active = 0;
    num_windows--;
    int *ids[] = { &gt_win_id, &fexp_win_id, &drag_id, &resize_id, &br_win_id, &ed_win_id, &ms_win_id, &sn_win_id, &pn_win_id, &nb_win_id };
    for (unsigned k = 0; k < sizeof ids / sizeof ids[0]; k++)
        if (*ids[k] > id) (*ids[k])--;                      // quem vinha depois desce uma posicao

    sound_note_on(0, 523, 15, SOUND_PIANO);
    balloon_redraw_rect(cx, cy, cw, ch);
    redraw_titlebar_of(num_windows - 1);                    // a nova janela de cima ganha o foco
    redraw_dock_icon(dic);
}

void balloon_set_title(BalloonWin id, const char *title) {
    if (id < 0 || id >= num_windows || !windows[id].active || !title) return;
    int i = 0;
    for (; title[i] && i < (int)sizeof(windows[id].title) - 1; i++)
        windows[id].title[i] = title[i];
    windows[id].title[i] = 0;
}

// Redesenho pedido pelo navegador DURANTE o carregamento (a rede bloqueia;
// sem isso a tela ficaria parada ate o fim). Repinta so a parte pedida.
// Pinta a area de texto do navegador; se a pagina so rolou e a janela esta toda a vista,
// antes move as linhas que continuam na tela copiando a VRAM.
static void br_draw_content_fast(int bcx, int bcy, int bcw, int bch) {
    if (win_exposed(br_win_id)) browser_blit_scroll(bcx, bcy, bcw, bch);
    browser_draw_content(bcx, bcy, bcw, bch);
}

static void browser_redraw_hook(int what) {
    if (br_win_id < 0 || !windows[br_win_id].active) return;
    Window *bw = &windows[br_win_id];
    int bcx = bw->x + 1;
    int bcy = bw->y + TITLEBAR_H + 1;
    int bcw = bw->w - 2;
    int bch = bw->h - TITLEBAR_H - 2;
    cursor_erase();
    if      (what == BR_REDRAW_URL)     browser_draw_url(bcx, bcy, bcw);
    else if (what == BR_REDRAW_CONTENT) br_draw_content_fast(bcx, bcy, bcw, bch);
    else                                draw_window(br_win_id);
    cursor_draw(mouse_x(), mouse_y());
}

static void icon_open_window(int idx) {
    const IconDef *def = &icon_defs[idx];
    for (int i = 0; i < BALLOON_MAX_WINDOWS; i++) {
        if (!windows[i].active) continue;
        const char *t = windows[i].title, *r = def->win_title;
        int eq = 1;
        for (int k = 0; r[k] || t[k]; k++)
            if (t[k] != r[k]) { eq = 0; break; }
        if (eq) return;
    }
    int wx = (VGA12_W - def->win_w) / 2 + idx * 20;
    int wy = (VGA12_H - def->win_h) / 2 + idx * 16;
    if (wx < 0) wx = 0;
    if (wy < MENUBAR_H) wy = MENUBAR_H;
    /* Garante que a janela caiba inteira na tela (640x480, com barra de menus em y=0..13) */
    if (wx + def->win_w > VGA12_W) wx = VGA12_W - def->win_w;
    // Longe da dock: janela que fica colada nela (ou cobre a dica) faz a dock repintar a cada
    // quadro, e o Snake repinta o tempo todo.
    if (wy + def->win_h > DOCK_Y - 24) wy = DOCK_Y - 24 - def->win_h;
    if (wy < MENUBAR_H) wy = MENUBAR_H;
    BalloonWin wid = balloon_open(def->win_title, wx, wy, def->win_w, def->win_h, def->draw_content);

    if (idx == 0 && wid != BALLOON_INVALID) {
        gterm_open(wid);
        redraw_win_area(wid);
    }
    if (idx == 1 && wid != BALLOON_INVALID) {
        fexp_win_id = wid;
        fexp_init_win();
        redraw_win_area(wid);
    }
    if (idx == 3 && wid != BALLOON_INVALID) {
        br_win_id = wid;
        browser_init();
        browser_set_redraw_hook(browser_redraw_hook);
    }
    if (idx == 4 && wid != BALLOON_INVALID) {
        ms_win_id = wid;
        ms_init();
        redraw_win_area(wid);
    }
    if (idx == 8 && wid != BALLOON_INVALID) {
        pn_win_id = wid;
        pn_sync();                          // comeca igual ao que esta valendo
        pn_sel = 0;
        redraw_win_area(wid);
    }
    if (idx == 7 && wid != BALLOON_INVALID) {
        sn_win_id = wid;
        snake_init();
        redraw_win_area(wid);
    }
    if (idx == 5 && wid != BALLOON_INVALID) {
        ed_open(wid, 0);
        redraw_win_area(wid);
    }
    if (idx == 6 && wid != BALLOON_INVALID) {
        redraw_win_area(wid);
    }
}

// ----------------------------------------------------------------
// Hit tests
// ----------------------------------------------------------------
static int hit_titlebar(int id, int mx_, int my_) {
    Window *w = &windows[id];
    return w->active
        && mx_ >= w->x && mx_ < w->x + w->w
        && my_ >= w->y && my_ < w->y + TITLEBAR_H;
}

static int hit_closebox(int id, int mx_, int my_) {
    Window *w = &windows[id];
    int cb_y = w->y + (TITLEBAR_H - CLOSEBOX_SZ) / 2;
    return w->active
        && mx_ >= w->x + 4 && mx_ < w->x + 4 + CLOSEBOX_SZ
        && my_ >= cb_y     && my_ < cb_y + CLOSEBOX_SZ;
}

static int hit_minbox(int id, int mx_, int my_) {
    Window *w = &windows[id];
    if (!w->active) return 0;
    int cb_y = w->y + (TITLEBAR_H - MINBOX_SZ) / 2;
    return mx_ >= w->x + 4 + MINBOX_OFF
        && mx_ <  w->x + 4 + MINBOX_OFF + MINBOX_SZ
        && my_ >= cb_y
        && my_ <  cb_y + MINBOX_SZ;
}

static int hit_maxbox(int id, int mx_, int my_) {
    Window *w = &windows[id];
    if (!w->active) return 0;
    int cb_y = w->y + (TITLEBAR_H - MAXBOX_SZ) / 2;
    return mx_ >= w->x + 4 + MAXBOX_OFF
        && mx_ <  w->x + 4 + MAXBOX_OFF + MAXBOX_SZ
        && my_ >= cb_y
        && my_ <  cb_y + MAXBOX_SZ;
}

static int hit_resizebox(int id, int mx_, int my_) {
    Window *w = &windows[id];
    if (!w->active || w->minimized) return 0;
    int gy = w->y + w->h - RESIZE_SZ;
    if (my_ < gy || my_ >= w->y + w->h) return 0;
    // canto direito
    if (mx_ >= w->x + w->w - RESIZE_SZ && mx_ < w->x + w->w) return 1;
    // canto esquerdo
    if (mx_ >= w->x && mx_ < w->x + RESIZE_SZ) return 2;
    return 0;
}

static int hit_menu_label(int menu, int mx_, int my_) {
    int lw = vga12h_textpx(menu_items[menu].label);
    return my_ >= 0 && my_ < MENUBAR_H
        && mx_ >= menu_items[menu].x - 2
        && mx_ <  menu_items[menu].x + lw + 2;
}

// Retorna o indice do item clicado dentro do dropdown aberto, ou -1.
static int dd_hit_item(int mx_, int my_) {
    if (dropdown_open < 0) return -1;
    int x, w, h, n; const DDItem *items;
    if (!dd_geom(dropdown_open, &x, &w, &h, &n, &items)) return -1;
    if (mx_ < x || mx_ >= x + w) return -1;
    if (my_ < DD_TOP || my_ >= DD_TOP + h) return -1;

    int y = DD_TOP + DD_PAD_TOP;
    for (int i = 0; i < n; i++) {
        if (items[i].sep_before) y += DD_SEP_GAP;
        if (my_ >= y && my_ < y + DD_ROW_H) return i;
        y += DD_ROW_H;
    }
    return -1;
}

static int hit_dd_area(int mx_, int my_) {
    if (dropdown_open < 0) return 0;
    int x, w, h, n; const DDItem *items;
    if (!dd_geom(dropdown_open, &x, &w, &h, &n, &items)) return 0;
    return mx_ >= x && mx_ < x + w && my_ >= DD_TOP && my_ < DD_TOP + h;
}

// Executa a acao do item (menu, idx) clicado. Retorna 1 se a Balloon deve encerrar;
// nesse caso exit_action diz por que (voltar ao shell, reiniciar ou desligar).
static int exit_action = BALLOON_EXIT_SHELL;
static int dd_full;   // 1 = a acao mexeu no desktop inteiro (papel de parede, "Atualizar"): repinta tudo

// Depois de uma acao de menu: so repinta o que mudou. A janela aberta ou fechada ja se repinta
// sozinha; aqui falta apagar o dropdown (e a barra). Tela inteira so quando a acao pede.
static void dd_after(int menu) {
    if (dd_full) { dd_full = 0; balloon_redraw(); }
    else redraw_menu_area(menu);
}

static int dd_execute(int menu, int idx) {
    if (menu == 0) {                       // ---- Menu Balloon ----
        if (idx == 0) {                     // Sobre o Balloon
            icon_selected = -1;
            icon_open_window(6);            // 6 = "Sobre" em icon_defs
        } else if (idx == 1) {              // Aparencia
            icon_selected = -1;
            icon_open_window(8);            // 8 = painel "Aparencia" em icon_defs
        } else {                            // 2 = Voltar ao Shell, 3 = Reiniciar, 4 = Desligar
            exit_action = idx - 2;          // 0, 1, 2 = BALLOON_EXIT_SHELL / REBOOT / POWEROFF
            return 1;
        }
    } else if (menu == 1) {                 // ---- Menu File ----
        if      (idx == 0) icon_open_window(0);   // Novo Terminal
        else if (idx == 1) icon_open_window(1);   // Abrir Explorador
        else if (idx == 2) icon_open_window(5);   // Abrir Editor
        else if (idx == 3) {                        // Fechar Janela (topo)
            for (int i = BALLOON_MAX_WINDOWS - 1; i >= 0; i--) {
                if (windows[i].active) { balloon_close(i); break; }
            }
        }
    } else if (menu == 2) {                 // ---- Menu Edit ----
        if (idx == 0) {                     // Limpar Terminal
            if (gt_win_id >= 0 && windows[gt_win_id].active) {
                gterm_clear();
                gt_print_prompt();
                gt_input_render();
                redraw_win_area(gt_win_id);
            }
        } else if (idx == 1) {              // Atualizar Desktop
            dd_full = 1;
        } else if (idx == 2) {              // Papel de Parede: passa pro proximo
            wallpaper_next();
            dd_full = 1;
        }
    }
    return 0;
}

// Traz a janela id para a frente. O que dela ja esta visivel na tela esta certo e fica como esta:
// so repinta as partes que estavam cobertas por janelas que agora ficam por baixo (e a barra de
// titulo, que muda de cor). 'full' = 1 repinta a janela toda: use quando ela estava minimizada
// (na tela so havia a barra) ou mudou de tamanho.
static int bring_to_front_ex(int id, int full) {
    if (id < 0 || id >= num_windows) return id;
    if (id == num_windows - 1) return id;

    // Retangulos da janela que estavam cobertos (area com sombra, das duas)
    int cov[BALLOON_MAX_WINDOWS][4], ncov = 0;
    {
        int ax, ay, aw, ah; win_area(id, &ax, &ay, &aw, &ah);
        for (int j = id + 1; j < num_windows; j++) {
            if (!windows[j].active) continue;
            int bx, by, bw, bh; win_area(j, &bx, &by, &bw, &bh);
            int x0 = ax > bx ? ax : bx, y0 = ay > by ? ay : by;
            int x1 = ax + aw < bx + bw ? ax + aw : bx + bw;
            int y1 = ay + ah < by + bh ? ay + ah : by + bh;
            if (x0 >= x1 || y0 >= y1) continue;
            cov[ncov][0] = x0; cov[ncov][1] = y0; cov[ncov][2] = x1 - x0; cov[ncov][3] = y1 - y0;
            ncov++;
        }
    }

    Window tmp = windows[id];
    for (int i = id; i < num_windows - 1; i++)
        windows[i] = windows[i + 1];
    windows[num_windows - 1] = tmp;
    int old_top = num_windows - 1;                 // quem estava em foco, antes da troca (indice antigo)

    if      (gt_win_id == id)           gt_win_id = num_windows - 1;
    else if (gt_win_id > id)            gt_win_id--;

    if      (fexp_win_id == id)         fexp_win_id = num_windows - 1;
    else if (fexp_win_id > id)          fexp_win_id--;

    if      (br_win_id == id)           br_win_id = num_windows - 1;
    else if (br_win_id > id)            br_win_id--;

    if      (ed_win_id == id)           ed_win_id = num_windows - 1;
    else if (ed_win_id > id)            ed_win_id--;

    if      (ms_win_id == id)           ms_win_id = num_windows - 1;
    else if (ms_win_id > id)            ms_win_id--;

    if      (pn_win_id == id)           pn_win_id = num_windows - 1;
    else if (pn_win_id > id)            pn_win_id--;

    if      (sn_win_id == id)           sn_win_id = num_windows - 1;
    else if (sn_win_id > id)            sn_win_id--;

    if      (nb_win_id == id)           nb_win_id = num_windows - 1;
    else if (nb_win_id > id)            nb_win_id--;

    // Repinta a barra de titulo da que perdeu o foco (depois da troca a antiga de cima
    // esta um indice abaixo) e da que ganhou, mais o que estava coberto
    redraw_titlebar_of(old_top - 1);
    if (full) {
        redraw_win_area(num_windows - 1);
    } else {
        redraw_titlebar_of(num_windows - 1);
        for (int k = 0; k < ncov; k++)
            balloon_redraw_rect(cov[k][0], cov[k][1], cov[k][2], cov[k][3]);
    }
    return num_windows - 1;
}

static int bring_to_front(int id) { return bring_to_front_ex(id, 0); }
// ----------------------------------------------------------------
// Teclado em toda a interface, como nos sistemas antigos:
//   - quem recebe as teclas e a janela do topo (a que tem o foco);
//   - Alt+Tab troca de janela, Alt+F4 fecha, F11 maximiza;
//   - F10 abre os menus da barra (setas, Enter, Esc);
//   - Menu / Shift+F10 abre o menu de contexto do item marcado;
//   - Win (ou Ctrl+Esc) vai pra dock; de la, seta pra cima chega nos icones do desktop;
//   - no explorador: setas, Enter, Backspace, Del, F2, F5, F7, Ctrl+C/X/V, Tab, digitar pra achar.
// ----------------------------------------------------------------
static int  dock_kb = 0;             // item da dock marcado (modo 1)
static char fx_ta[12];               // letras digitadas no explorador ("digitar pra achar")
static int  fx_ta_len = 0;
static uint32_t fx_ta_t = 0;

static int top_window(void) {        // janela com o foco: a mais alta que esta aberta e nao minimizada
    for (int i = num_windows - 1; i >= 0; i--)
        if (windows[i].active && !windows[i].minimized) return i;
    return -1;
}

// Fecha como o botao de fechar faz (solta os ganchos do terminal e do explorador antes)
static void win_close_ui(int i) {
    if (i < 0 || !windows[i].active) return;
    if (i == gt_win_id)   { terminal_set_hook(0); gt_win_id = -1; }
    if (i == fexp_win_id) { fexp_win_id = -1; }
    balloon_close(i);
}

// Maximiza / restaura, igual o botao do meio
static void win_toggle_max(int i) {
    if (i < 0 || !windows[i].active) return;
    Window *w = &windows[i];
    if (!w->maximized) {
        w->saved_x = w->x; w->saved_y = w->y; w->saved_w = w->w; w->saved_h = w->h;
        w->x = 0; w->y = MENUBAR_H; w->w = VGA12_W; w->h = DOCK_Y - 2 - MENUBAR_H;   // para em cima da dock, sem cobrir nem cortar
        w->maximized = 1;
    } else {
        w->x = w->saved_x; w->y = w->saved_y; w->w = w->saved_w; w->h = w->saved_h;
        w->maximized = 0;
    }
    w->minimized = 0;
    balloon_redraw();
}

// Jogo (Cobrinha / Campo Minado): pinta so o que mudou quando a janela esta livre; senao repinta a janela
static void game_flush_now(int id, void (*flush)(int, int, int, int)) {
    if (id < 0 || !windows[id].active || windows[id].minimized) return;
    if (!win_exposed(id)) { redraw_win_area(id); return; }
    Window *w = &windows[id];
    cursor_erase();
    flush(w->x + 1, w->y + TITLEBAR_H + 1, w->w - 2, w->h - TITLEBAR_H - 2);
    cursor_draw(mouse_x(), mouse_y());
}
#define sn_flush_now() game_flush_now(sn_win_id, snake_flush)
#define ms_flush_now() game_flush_now(ms_win_id, ms_flush)

// Campo Minado trocou de nivel: ajusta o tamanho da janela (se nao estiver maximizada) e o titulo
static void ms_apply_level(void) {
    if (ms_win_id < 0 || !windows[ms_win_id].active) return;
    Window *w = &windows[ms_win_id];
    char t[32] = "Campo Minado - ";
    int n = 15;
    for (const char *p = ms_level_name(); *p && n < (int)sizeof t - 1; p++) t[n++] = *p;
    t[n] = 0;
    balloon_set_title(ms_win_id, t);
    if (!w->maximized) {
        int cw, ch;
        ms_window_size(&cw, &ch);
        int nw = cw, nh = ch + TITLEBAR_H;
        if (nw > VGA12_W) nw = VGA12_W;
        if (nh > VGA12_H - MENUBAR_H) nh = VGA12_H - MENUBAR_H;
        if (w->x + nw > VGA12_W) w->x = VGA12_W - nw;
        if (w->y + nh > VGA12_H) w->y = VGA12_H - nh;
        if (w->x < 0) w->x = 0;
        if (w->y < MENUBAR_H) w->y = MENUBAR_H;
        w->w = nw; w->h = nh;
        w->min_w = nw; w->min_h = nh;                    // o campo inteiro precisa caber
    }
    balloon_redraw();                                     // o tamanho mudou: repinta tudo
}

// Alt+Tab: traz a janela mais de baixo pra frente (apertando de novo, passa pela proxima...)
static void kb_alt_tab(void) {
    int n = 0, lo = -1;
    for (int i = 0; i < num_windows; i++) if (windows[i].active) { if (lo < 0) lo = i; n++; }
    if (n < 2) return;
    int was_min = windows[lo].minimized;
    windows[lo].minimized = 0;
    bring_to_front_ex(lo, was_min);
    if (was_min) redraw_dock_icon(dock_icon_of(windows[num_windows - 1].title));
}

// ---- Explorador: abrir o item (Enter ou duplo clique) ----
static void fx_activate(int idx) {
    if (idx < 0 || idx >= fexp.entry_count) return;
    if (fexp.is_dir[idx]) {
        if (fexp_open_dir(idx)) fx_inv_all();
        return;
    }
    int is_bin = ext_is(fexp.ext[idx], "BIN");
    int is_cha = ext_is(fexp.ext[idx], "CHA");
    if (fexp_pick_mode && (is_bin || is_cha)) {
        // Modo "Novo Atalho": escolher cria o atalho em vez de rodar o programa
        char fp[64]; fexp_fullpath(idx, fp, sizeof fp);
        int slot = desktop_add_shortcut(fp);
        fexp_pick_mode = 0;
        if (slot >= 0) redraw_icon_area(slot);
    } else if (!fexp_pick_mode && (is_bin || is_cha)) {
        // Executa direto, sem abrir terminal
        char fp[64]; fexp_fullpath(idx, fp, sizeof fp);
        run_program_silent(fp);
        fexp_load_entries();
        balloon_redraw();
    } else if (!fexp_pick_mode && fo_archive_kind(fexp.ext[idx])) {
        fx_extract(idx, 0);               // zip/tar/tgz/gz: extrai numa pasta nova
    } else {
        terminal_writestring("Arquivo: ");
        terminal_writestring(fexp.names[idx]);
        if (fexp.ext[idx][0]) {
            terminal_putchar('.');
            terminal_writestring(fexp.ext[idx]);
        }
        terminal_putchar('\n');
    }
}

static int fx_vis(void) {            // quantas linhas cabem na lista
    int ox, oy, cw, ch, vis = 1;
    if (fx_content(&ox, &oy, &cw, &ch)) fx_geom(cw, ch, &vis, 0, 0, 0);
    return vis;
}

// Marca o item idx (trazendo ele pra tela) repintando so o que mudou
static void fx_sel_to(int idx) {
    int n = fexp.entry_count;
    if (n <= 0) return;
    if (idx < 0) idx = 0;
    if (idx >= n) idx = n - 1;
    int vis = fx_vis(), old = fexp.selected, oscroll = fexp.scroll;
    fexp.msg[0] = 0;
    fexp.selected = idx;
    if (idx < fexp.scroll) fexp.scroll = idx;
    else if (idx >= fexp.scroll + vis) fexp.scroll = idx - vis + 1;
    if (fexp.scroll != oscroll) { fx_list_scrolled(oscroll); fx_inv_row(old); fx_inv_row(idx); }
    else { fx_inv_row(old); fx_inv_row(idx); }
    fx_inv_status_sel();
}

static int fx_is_dotdot(int i) { return i >= 0 && i < fexp.entry_count && fexp.is_dir[i] && fexp.names[i][0] == '.'; }

static void fx_drive_step(int dir) {  // Tab / Shift+Tab: proxima unidade
    int cnt = vfs_drive_count(), cur = 0;
    if (cnt < 2) return;
    for (int i = 0; i < cnt; i++) {
        char a = vfs_drive_letter(i), b = fexp.drive;
        if (a >= 'a' && a <= 'z') a = (char)(a - 32);
        if (b >= 'a' && b <= 'z') b = (char)(b - 32);
        if (a == b) cur = i;
    }
    fexp_set_drive(vfs_drive_letter((cur + dir + cnt) % cnt));
    fx_inv_all();
}

static void fx_typeahead(int c) {     // digitar as primeiras letras leva ate o arquivo
    uint32_t now = timer_get_ticks();
    if (now - fx_ta_t > 1000 || fx_ta_len >= (int)sizeof fx_ta - 1) fx_ta_len = 0;
    fx_ta_t = now;
    fx_ta[fx_ta_len++] = (char)((c >= 'a' && c <= 'z') ? c - 32 : c);
    fx_ta[fx_ta_len] = 0;
    int n = fexp.entry_count;
    if (n <= 0) return;
    int start = fexp.selected < 0 ? 0 : fexp.selected;
    for (int k = 0; k < n; k++) {
        int i = (start + (fx_ta_len == 1 ? 1 : 0) + k) % n;       // 1a letra: comeca depois do atual
        if (fx_is_dotdot(i)) continue;
        char nm[16]; int m = 0;
        for (const char *p = fexp.names[i]; *p && m < 9; p++) nm[m++] = (*p >= 'a' && *p <= 'z') ? (char)(*p - 32) : *p;
        if (fexp.ext[i][0]) { nm[m++] = '.'; for (const char *p = fexp.ext[i]; *p && m < 14; p++) nm[m++] = (*p >= 'a' && *p <= 'z') ? (char)(*p - 32) : *p; }
        nm[m] = 0;
        int ok = 1;
        for (int q = 0; q < fx_ta_len; q++) if (nm[q] != fx_ta[q]) { ok = 0; break; }
        if (ok) { fx_sel_to(i); return; }
    }
}

// Teclas do explorador (ele esta em foco)
static void fx_key(int key) {
    int n = fexp.entry_count, sel = fexp.selected, vis = fx_vis();
    int cur = sel < 0 ? 0 : sel;
    switch (key) {
    case KEY_UP:    fx_sel_to(sel < 0 ? 0 : sel - 1); break;
    case KEY_DOWN:  fx_sel_to(sel < 0 ? 0 : sel + 1); break;
    case KEY_HOME:  fx_sel_to(0); break;
    case KEY_END:   fx_sel_to(n - 1); break;
    case KEY_PGUP:  fx_sel_to(cur - (vis - 1)); break;
    case KEY_PGDN:  fx_sel_to(cur + (vis - 1)); break;
    case '\n': case '\r':
        if (sel >= 0) fx_activate(sel);
        break;
    case KEY_RIGHT:
        if (sel >= 0 && fexp.is_dir[sel]) fx_activate(sel);          // entra na pasta
        break;
    case KEY_LEFT: case '\b':
        if (n > 0 && fx_is_dotdot(0) && fexp_open_dir(0)) fx_inv_all();   // sobe uma pasta
        break;
    case KEY_DEL:
        if (sel >= 0 && !fx_is_dotdot(sel)) {
            ctx_fexp_idx = sel;
            ctx_execute(fexp.is_dir[sel] ? CTX_DELETE_DIR : CTX_DELETE_FILE);   // pasta pede confirmacao (aperta Del de novo)
        }
        break;
    case KEY_F2:
        if (sel >= 0 && !fx_is_dotdot(sel)) { ctx_fexp_idx = sel; ctx_execute(CTX_RENAME); }
        break;
    case KEY_F5:  ctx_execute(CTX_REFRESH);    break;
    case KEY_F7:  ctx_execute(CTX_NEW_FOLDER); break;
    case 3:       /* Ctrl+C */ if (sel >= 0 && !fx_is_dotdot(sel)) { ctx_fexp_idx = sel; ctx_execute(CTX_COPY); } break;
    case 24:      /* Ctrl+X */ if (sel >= 0 && !fx_is_dotdot(sel)) { ctx_fexp_idx = sel; ctx_execute(CTX_CUT); }  break;
    case 22:      /* Ctrl+V */ ctx_fexp_idx = -1; ctx_execute(CTX_PASTE); break;
    case '\t':        fx_drive_step(1);  break;
    case KEY_BACKTAB: fx_drive_step(-1); break;
    case KEY_ESC:
        if (fx_ta_len && timer_get_ticks() - fx_ta_t <= 1000) fx_ta_len = 0;   // Esc limpa a busca em andamento
        else win_close_ui(fexp_win_id);
        return;
    default:
        if (key >= 32 && key < 127) fx_typeahead(key);
        break;
    }
    fx_flush();
}

// ---- Menu de contexto pelo teclado ----
static void kb_ctx_at(int px, int py) {
    ctx_build(px, py);
    if (ctx_nitems > 0) {
        ctx_show(px, py);
        ctx_hover = 0;                         // ja abre com o primeiro item marcado
        cursor_erase();
        ctx_draw();
        cursor_draw(mouse_x(), mouse_y());
    }
}

static void kb_menu_key(void) {
    int tw = top_window();
    if (kb_mode == 2 || tw < 0) {
        int ix, iy;
        if (icon_selected >= 0 && dicons[icon_selected].used) { icon_pos(icon_selected, &ix, &iy); kb_ctx_at(ix + ICON_IMG_W / 2, iy + ICON_IMG_H / 2); }
        else kb_ctx_at(VGA12_W / 2, VGA12_H / 3);              // espaco livre do desktop
    } else if (tw == fexp_win_id) {
        int ox, oy, cw, ch;
        if (!fx_content(&ox, &oy, &cw, &ch)) return;
        if (fexp.selected < 0 && fexp.entry_count > 0) { fx_sel_to(0); fx_flush(); }
        int vis = fx_vis(), y;
        if (fexp.selected >= 0 && fexp.selected >= fexp.scroll && fexp.selected < fexp.scroll + vis)
            y = oy + FX_ROWS_Y + (fexp.selected - fexp.scroll) * UI_ROW_H + UI_ROW_H / 2;
        else
            y = oy + FX_ROWS_Y + UI_ROW_H / 2;                 // lista vazia: espaco em branco
        kb_ctx_at(ox + UI_PAD + 30, y);
    } else {
        kb_ctx_at(windows[tw].x + 20, windows[tw].y + TITLEBAR_H + 4);
    }
}

static void kb_ctx_key(int key) {          // com o menu de contexto aberto
    if (key == KEY_UP || key == KEY_DOWN) {
        int n = ctx_nitems;
        if (n <= 0) return;
        ctx_hover = (key == KEY_DOWN) ? (ctx_hover + 1) % n : (ctx_hover <= 0 ? n - 1 : ctx_hover - 1);
        cursor_erase(); ctx_draw(); cursor_draw(mouse_x(), mouse_y());
    } else if (key == KEY_HOME || key == KEY_END) {
        ctx_hover = (key == KEY_HOME) ? 0 : ctx_nitems - 1;
        cursor_erase(); ctx_draw(); cursor_draw(mouse_x(), mouse_y());
    } else if (key == '\n' || key == '\r') {
        int sel = ctx_hover;
        ctx_close();
        if (sel >= 0 && sel < ctx_nitems) ctx_execute(ctx_items[sel].action);
    } else if (key == KEY_ESC || key == KEY_MENU || key == KEY_F10) {
        ctx_close();
    }
}

// ---- Menus da barra (Balloon / File / Edit) ----
static void kb_open_menu(int m) {
    int was = dropdown_open;
    dropdown_open = m;
    dd_sel = (m >= 0) ? 0 : -1;
    redraw_menu_area(was);
    if (m >= 0) redraw_menu_area(m);
}

static int kb_menu_by_letter(char l) {
    for (int i = 0; menu_items[i].label; i++) if (menu_items[i].mn == l) return i;
    return -1;
}

static int kb_dd_key(int key) {            // devolve 1 se o Balloon deve sair
    int nm = 0; while (menu_items[nm].label) nm++;
    int n; dd_menu_items(dropdown_open, &n);
    if (key == KEY_LEFT || key == KEY_RIGHT) {
        int m = (dropdown_open + (key == KEY_RIGHT ? 1 : nm - 1)) % nm;
        kb_open_menu(m);
    } else if (key == KEY_UP || key == KEY_DOWN) {
        if (n <= 0) return 0;
        if (dd_sel < 0) dd_sel = 0;
        else dd_sel = (key == KEY_DOWN) ? (dd_sel + 1) % n : (dd_sel + n - 1) % n;
        redraw_menu_area(dropdown_open);
    } else if (key == KEY_HOME || key == KEY_END) {
        dd_sel = (key == KEY_HOME) ? 0 : n - 1;
        redraw_menu_area(dropdown_open);
    } else if (key == '\n' || key == '\r') {
        int menu = dropdown_open, item = dd_sel < 0 ? 0 : dd_sel;
        dropdown_open = -1; dd_sel = -1;
        if (dd_execute(menu, item)) return 1;
        dd_after(menu);
    } else if (key >= KEY_ALT_LETTER && key < KEY_ALT_LETTER + 26) {   // Alt+letra com menu aberto: troca de menu
        int m = kb_menu_by_letter('a' + (key - KEY_ALT_LETTER));
        if (m >= 0) kb_open_menu(m);
    } else if ((key >= 'a' && key <= 'z') || (key >= 'A' && key <= 'Z')) {   // letra sublinhada: executa o item
        char l = (char)(key | 32);
        const DDItem *its = dd_menu_items(dropdown_open, &n);
        for (int i = 0; i < n; i++) {
            if (its[i].mn != l) continue;
            int menu = dropdown_open;
            dropdown_open = -1; dd_sel = -1;
            if (dd_execute(menu, i)) return 1;
            dd_after(menu);
            break;
        }
    } else if (key == KEY_ESC || key == KEY_F10) {
        int was = dropdown_open;
        dropdown_open = -1; dd_sel = -1;
        redraw_menu_area(was);
    }
    return 0;
}

// ---- Dock e icones do desktop ----
static void dock_activate(int di) {       // igual a um clique do mouse no icone da dock
    int win = find_window_for_icon(di);
    if (win >= 0) {
        Window *w = &windows[win];
        if (!w->minimized && win == num_windows - 1) {
            w->minimized = 1;
            balloon_redraw_rect(w->x, w->y, w->w + SHADOW_SZ, w->h + SHADOW_SZ);
        } else {
            int was_min = w->minimized;
            w->minimized = 0;
            if (win == num_windows - 1)      // ja era a de cima: nao ha troca, so repinta
                balloon_redraw_rect(w->x, w->y, w->w + SHADOW_SZ, w->h + SHADOW_SZ);
            else bring_to_front_ex(win, was_min);
        }
    } else {
        icon_open_window(di);
    }
    redraw_dock_icon(di);
}

static void kb_icon_select(int di) {
    int old = icon_selected;
    icon_selected = di; icon_last_clicked = di;
    redraw_icon_area(old);
    redraw_icon_area(di);
}

static void kb_icon_move(int key) {        // vai pro icone vizinho na direcao da seta
    int cur = icon_selected;
    if (cur < 0 || !dicons[cur].used) {    // sem selecao: comeca pelo primeiro (coluna, depois linha)
        int best = -1;
        for (int i = 0; i < DESKTOP_MAX_ICONS; i++) {
            if (!dicons[i].used) continue;
            if (best < 0 || dicons[i].col < dicons[best].col ||
                (dicons[i].col == dicons[best].col && dicons[i].row < dicons[best].row)) best = i;
        }
        if (best >= 0) kb_icon_select(best);
        return;
    }
    int best = -1, bs = 0x7fffffff;
    for (int i = 0; i < DESKTOP_MAX_ICONS; i++) {
        if (!dicons[i].used || i == cur) continue;
        int dc = dicons[i].col - dicons[cur].col, dr = dicons[i].row - dicons[cur].row;
        int adc = dc < 0 ? -dc : dc, adr = dr < 0 ? -dr : dr, sc = -1;
        if      (key == KEY_LEFT  && dc < 0) sc = adc * 100 + adr;
        else if (key == KEY_RIGHT && dc > 0) sc = adc * 100 + adr;
        else if (key == KEY_UP    && dr < 0) sc = adr * 100 + adc;
        else if (key == KEY_DOWN  && dr > 0) sc = adr * 100 + adc;
        if (sc >= 0 && sc < bs) { bs = sc; best = i; }
    }
    if (best >= 0) kb_icon_select(best);
}

static void kb_dock_set(int i) { dock_kb = i; dock_tip_set(i); }

static void kb_mode_set(int m) {           // 0 = janelas, 1 = dock, 2 = icones
    if (kb_mode == 1 && m != 1) dock_tip_set(-1);
    kb_mode = m;
    if (m == 1) kb_dock_set(dock_kb);
}

static void kb_dock_key(int key) {
    if      (key == KEY_LEFT)  kb_dock_set((dock_kb + ICON_COUNT - 1) % ICON_COUNT);
    else if (key == KEY_RIGHT) kb_dock_set((dock_kb + 1) % ICON_COUNT);
    else if (key == KEY_HOME)  kb_dock_set(0);
    else if (key == KEY_END)   kb_dock_set(ICON_COUNT - 1);
    else if (key == '\n' || key == '\r') { int di = dock_kb; kb_mode_set(0); dock_activate(di); }
    else if (key == KEY_UP)    { kb_mode_set(2); if (icon_selected < 0) kb_icon_move(KEY_DOWN); }
    else if (key == KEY_ESC)   kb_mode_set(0);
}

static void kb_desk_key(int key) {         // setas escolhem o icone, Enter abre
    if (key == KEY_LEFT || key == KEY_RIGHT || key == KEY_UP || key == KEY_DOWN) kb_icon_move(key);
    else if ((key == '\n' || key == '\r') && icon_selected >= 0 && dicons[icon_selected].used) {
        int di = icon_selected;
        icon_selected = -1; icon_last_clicked = -1;
        if (dicons[di].kind == ICON_KIND_BUILTIN) {
            icon_open_window(dicons[di].builtin_idx);
            redraw_icon_area(di);
            kb_mode = 0;                                   // abriu uma janela: o foco vai pra ela
        } else {
            run_program_silent(dicons[di].path);
            balloon_redraw();
        }
    }
    else if (key == KEY_ESC) {
        int old = icon_selected;
        icon_selected = -1; icon_last_clicked = -1;
        redraw_icon_area(old);
        kb_mode = 0;
    }
}

// ---- Navegador: depois de cada tecla repinta so o que ele pediu ----
static void kb_browser_key(int key) {
    int br_redraw = browser_key(key);
    Window *bw = &windows[br_win_id];
    int bcx = bw->x + 1, bcy = bw->y + TITLEBAR_H + 1, bcw = bw->w - 2, bch = bw->h - TITLEBAR_H - 2;
    if (br_redraw == BR_REDRAW_FULL) {
        const char *pt = browser_page_title();
        balloon_set_title(br_win_id, pt ? pt : "Browser");
        cursor_erase();
        draw_window(br_win_id);
        cursor_draw(mouse_x(), mouse_y());
    } else if (br_redraw == BR_REDRAW_URL) {
        cursor_erase();
        browser_draw_url(bcx, bcy, bcw);
        cursor_draw(mouse_x(), mouse_y());
    } else if (br_redraw == BR_REDRAW_CONTENT) {
        cursor_erase();
        br_draw_content_fast(bcx, bcy, bcw, bch);
        cursor_draw(mouse_x(), mouse_y());
    }
}

// Ponto unico de entrada das teclas. Devolve 1 se o Balloon deve terminar.
static int kb_dispatch(int key) {
    // 0. Janelinha de nome (renomear / nova pasta): modal, fica com tudo
    if (nb_win_id >= 0 && windows[nb_win_id].active) { nb_key(key); return 0; }
    // 1. Menu de contexto aberto
    if (ctx_open) { kb_ctx_key(key); return 0; }
    // 2. Menu da barra aberto
    if (dropdown_open >= 0) return kb_dd_key(key);

    // 3. Atalhos que valem em qualquer lugar
    int tw = top_window();
    switch (key) {
    case KEY_ALT_TAB: kb_mode_set(0); kb_alt_tab(); return 0;
    case KEY_ALT_F4:  if (tw >= 0) win_close_ui(tw); return 0;
    case KEY_F10:     kb_mode_set(0); kb_open_menu(0); return 0;
    }
    if (key >= KEY_ALT_LETTER && key < KEY_ALT_LETTER + 26) {                  // Alt+B / Alt+F / Alt+E: abre o menu
        int m = kb_menu_by_letter('a' + (key - KEY_ALT_LETTER));
        if (m >= 0) { kb_mode_set(0); kb_open_menu(m); }
        return 0;
    }
    switch (key) {
    case KEY_MENU:    kb_menu_key(); return 0;
    case KEY_WIN:     kb_mode_set(kb_mode == 1 ? 0 : 1); return 0;
    case KEY_F11:     if (tw >= 0) win_toggle_max(tw); return 0;
    }

    // 4. Dock e desktop
    if (kb_mode == 1) { kb_dock_key(key); return 0; }
    if (kb_mode == 2 || tw < 0) { kb_desk_key(key); return 0; }

    // 5. Janela em foco
    if (tw == fexp_win_id) { fx_key(key); return 0; }      // o explorador usa as teclas extras (F2, F5, F7, Shift+Tab...)
    if (key >= KEY_INS && key <= 0x9F) return 0;           // as outras janelas nao conhecem as teclas extras
    if      (tw == gt_win_id)   gterm_key(key);
    else if (tw == br_win_id)   kb_browser_key(key);
    else if (tw == ed_win_id)   editor_key(key);
    else if (tw == ms_win_id) {                                                // Campo Minado: setas, Espaco, F, N, 1-4, M
        int mk = ms_key(key);
        if (mk == 2)      ms_apply_level();
        else if (mk == 1) ms_flush_now();
        else if (key == KEY_ESC) win_close_ui(tw);
    }
    else if (tw == pn_win_id) {                                                // Aparencia: setas, Tab, R
        if (!pn_key(key) && key == KEY_ESC) win_close_ui(tw);
    }
    else if (tw == sn_win_id) {                                                // Cobrinha: setas/WASD, P, N, M, 1-3
        int sk = snake_key(key);
        if (sk == 2)      sn_flush_now();
        else if (key == KEY_ESC) win_close_ui(tw);
    }
    else if (key == KEY_ESC)    win_close_ui(tw);           // janelas sem teclado proprio: Esc fecha
    return 0;
}

// ----------------------------------------------------------------
// Loop de eventos
// ----------------------------------------------------------------
// Saindo do Balloon: o terminal do shell volta a escrever na tela de verdade (e nao na janela)
static void balloon_leave(void) {
    terminal_set_hook(0);
    gt_win_id = -1;
    keyboard_set_extended(0);
}

int balloon_run(void) {
    static int drag_id = -1;
    static int drag_ox = 0, drag_oy = 0;
    int btn_prev = 0;
    uint32_t last_tick = 0;
    int      dock_hover = -1;          // icone da dock sob o mouse
    uint32_t dock_hover_t = 0;         // desde quando
    int last_click_time = 0;
    int last_click_idx = -1;

    keyboard_set_extended(1);          // liga PgUp/PgDn, F1-F12, Alt+Tab, Menu, Win...
    while (1) {
        // ---- Teclado ----
	while (keyboard_available()) {
	    int key = getchar_nonblock();
	    if (key < 0) break;
	    if (kb_dispatch(key)) { balloon_leave(); return exit_action; }
	    if (cur_sx < 0) cursor_draw(mouse_x(), mouse_y());      // garante o mouse na tela depois de repintar
	}

        // ---- Dica da dock: aparece depois de ~0,4 s com o mouse parado em cima do icone ----
        {
            int dh = -1;
            if (drag_id < 0 && resize_id < 0 && !ctx_open && dropdown_open < 0 &&
                !(mouse_buttons() & MOUSE_BTN_LEFT))
                dh = hit_dock(mouse_x(), mouse_y());
            if (dh != dock_hover) {
                dock_hover = dh;
                dock_hover_t = timer_get_ticks();
                if (dock_tip >= 0) dock_tip_set(-1);          // saiu do icone: some
            } else if (dh >= 0 && dock_tip != dh && timer_get_ticks() - dock_hover_t >= 400) {
                dock_tip_set(dh);
            }
        }

        // ---- Relogio da cobrinha (pausa sozinha quando perde o foco) ----
        if (sn_win_id >= 0 && windows[sn_win_id].active) {
            int sfocus = !windows[sn_win_id].minimized && top_window() == sn_win_id;
            int sp = snake_pulse(timer_get_ticks(), sfocus);
            if (sp) sn_flush_now();
        }

        // ---- Relogio do Campo Minado: o tempo anda sozinho, repinta so o cabecalho ----
        if (ms_win_id >= 0 && windows[ms_win_id].active && !windows[ms_win_id].minimized && ms_pending() && win_exposed(ms_win_id))
            ms_flush_now();

        // ---- Atualiza relógio ----
	if (!mouse_moved()) {
	    asm volatile ("hlt");
	    if (timer_get_ticks() - last_tick >= 1000) {
	        last_tick = timer_get_ticks();
	        redraw_clock_only();
	    }
	    continue;
	}

        int mx_ = mouse_x();
        int my_ = mouse_y();
        int btn = mouse_buttons();

	// ---- Menu de contexto aberto ----
	if (ctx_open) {
	    int hover = ctx_hit_item(mx_, my_);
	    if (hover != ctx_hover) {
	        ctx_hover = hover;
	        cursor_erase();
	        ctx_draw();
	        cursor_draw(mx_, my_);
	    }
	    if ((btn & MOUSE_BTN_LEFT) && !(btn_prev & MOUSE_BTN_LEFT)) {
	        int sel = ctx_hit_item(mx_, my_);
	        ctx_close();
	        if (sel >= 0) ctx_execute(ctx_items[sel].action);
	        btn_prev = btn;
	        continue;
	    }
	    if ((btn & MOUSE_BTN_RIGHT) && !(btn_prev & MOUSE_BTN_RIGHT)) {
	        ctx_close();
	        btn_prev = btn;
	        continue;
	    }
	}

	// ---- Botão direito ----
	if ((btn & MOUSE_BTN_RIGHT) && !(btn_prev & MOUSE_BTN_RIGHT)) {
	    int handled = 0;

	    // Campo Minado tem prioridade absoluta
	    if (ms_win_id >= 0 && windows[ms_win_id].active && !windows[ms_win_id].minimized) {
	        Window *mw = &windows[ms_win_id];
	        int mcx = mw->x + 1;
	        int mcy = mw->y + TITLEBAR_H + 1;
	        int mcw = mw->w - 2;
	        int mch = mw->h - TITLEBAR_H - 2;
	        if (mx_ >= mcx && mx_ < mcx + mcw && my_ >= mcy && my_ < mcy + mch) {
	            ms_click(mx_, my_, mcx, mcy, mcw, mch, 1);
	            ms_flush_now();
	            handled = 1;
	        }
	    }

	    if (!handled) {
	        ctx_build(mx_, my_);
	        if (ctx_nitems > 0) ctx_show(mx_, my_);
	    }
	}

        // ---- Borda de descida do botão esquerdo ----
        if ((btn & MOUSE_BTN_LEFT) && !(btn_prev & MOUSE_BTN_LEFT)) {
            if (kb_mode) { kb_mode = 0; dock_tip_set(-1); }     // clicou: o teclado volta pras janelas

            // 1. Menus da barra (Balloon / File / Edit)
            {
                int clicked_menu = -1;
                for (int mi = 0; menu_items[mi].label; mi++) {
                    if (hit_menu_label(mi, mx_, my_)) { clicked_menu = mi; break; }
                }
                if (clicked_menu >= 0) {
                    int was_open = dropdown_open;
                    dd_sel = -1;
                    dropdown_open = (dropdown_open == clicked_menu) ? -1 : clicked_menu;
                    redraw_menu_area(was_open);
                    redraw_menu_area(dropdown_open);
                    goto done_click;
                }
            }

            // 2. Dropdown
            if (dropdown_open >= 0) {
                int item = dd_hit_item(mx_, my_);
                if (item >= 0) {
                    int menu = dropdown_open;
                    dropdown_open = -1;
                    int should_exit = dd_execute(menu, item);
                    if (should_exit) { balloon_leave(); return exit_action; }
                    dd_after(menu);
                    goto done_click;
                }
                if (!hit_dd_area(mx_, my_)) {
                    int was_open = dropdown_open;
                    dropdown_open = -1;
                    redraw_menu_area(was_open);
                }
                goto done_click;
            }

            // 3. Close boxes
            for (int i = BALLOON_MAX_WINDOWS - 1; i >= 0; i--) {
                if (hit_closebox(i, mx_, my_)) {
                    if (i == gt_win_id) {
                        terminal_set_hook(0);
                        gt_win_id = -1;
                    }
                    if (i == fexp_win_id) {
                        fexp_win_id = -1;
                    }
                    balloon_close(i);
                    goto done_click;
                }
		// Minimizar / restaurar janela
		if (hit_minbox(i, mx_, my_)) {
		    windows[i].minimized = !windows[i].minimized;
		    balloon_redraw_rect(windows[i].x, windows[i].y,
		                        windows[i].w + SHADOW_SZ, windows[i].h + SHADOW_SZ);   // area cheia (a maior das duas)
		    redraw_dock_icon(dock_icon_of(windows[i].title));   // indicador: cheio <-> tracejado
		    goto done_click;
                }
		// Maximizar / restaurar janela
		if (hit_maxbox(i, mx_, my_)) {
		    win_toggle_max(i);                   // mesma rotina do F11
		    goto done_click;
		}
            }

	    // Redimensionar janela
	    for (int i = num_windows - 1; i >= 0; i--) {
	        if (!windows[i].active || windows[i].minimized) continue;
	        int side = hit_resizebox(i, mx_, my_);
	        if (side) {
	            int new_id = bring_to_front(i);
	            resize_id   = new_id;
	            resize_left = (side == 2);
	            resize_ox   = windows[new_id].x + windows[new_id].w - mx_;
      	            resize_oy   = windows[new_id].y + windows[new_id].h - my_;
	            pending_x = windows[new_id].x;
	            pending_y = windows[new_id].y;
	            pending_w = windows[new_id].w;
	            pending_h = windows[new_id].h;
	            cursor_erase();
	            outline_move_to(pending_x, pending_y, pending_w, pending_h);
	            cursor_draw(mx_, my_);
        	    goto done_click;
                }
	    }

	    // 4. Arrastar janela pela titlebar
	    for (int i = BALLOON_MAX_WINDOWS - 1; i >= 0; i--) {
	        if (hit_titlebar(i, mx_, my_)) {
	            int new_id = bring_to_front(i);
	            drag_id = new_id;
	            drag_ox = mx_ - windows[new_id].x;
	            drag_oy = my_ - windows[new_id].y;
	            pending_x = windows[new_id].x;
	            pending_y = windows[new_id].y;
	            cursor_erase();
	            outline_move_to(pending_x, pending_y, windows[new_id].w, windows[new_id].h);
	            cursor_draw(mx_, my_);
	            goto done_click;
	        }
	    }

            // 4.5. Cliques na dock
            {
                int di = hit_dock(mx_, my_);
                if (di >= 0) {
                    dock_tip_set(-1);
                    dock_hover = -1;
                    int win = find_window_for_icon(di);
                    if (win >= 0) {
                        Window *w = &windows[win];
                        if (!w->minimized && win == num_windows - 1) {
                            // ja esta na frente e em foco: clicar de novo minimiza
                            w->minimized = 1;
                            balloon_redraw_rect(w->x, w->y, w->w + SHADOW_SZ, w->h + SHADOW_SZ);
                        } else {
                            // minimizada ou escondida atras de outras: restaura e traz pra frente
                            int was_min = w->minimized;
                            w->minimized = 0;
                            if (win == num_windows - 1)      // ja era a de cima: so repinta
                                balloon_redraw_rect(w->x, w->y, w->w + SHADOW_SZ, w->h + SHADOW_SZ);
                            else bring_to_front_ex(win, was_min);
                        }
                    } else {
                        icon_open_window(di);
                    }
                    redraw_dock_icon(di);
                    goto done_click;
                }
            }

            // 5. Cliques nos ícones do desktop (inicia press; drag/click decidido depois)
            {
                int clicked = -1;
                for (int i = 0; i < DESKTOP_MAX_ICONS; i++)
                    if (hit_icon(i, mx_, my_)) { clicked = i; break; }
                if (clicked >= 0) {
                    icon_press_id = clicked;
                    icon_press_mx = mx_; icon_press_my = my_;
                    icon_dragging = 0;
                    goto done_click;
                }
                if (icon_selected >= 0) {
                    int old = icon_selected;
                    icon_selected     = -1;
                    icon_last_clicked = -1;
                    redraw_icon_area(old);
                }
            }

	    if (pn_win_id >= 0 && windows[pn_win_id].active && !windows[pn_win_id].minimized &&
	        pn_win_id == top_window()) {
	        Window *pw = &windows[pn_win_id];
	        int pcx = pw->x + 1, pcy = pw->y + TITLEBAR_H + 1;
	        if (mx_ >= pcx && mx_ < pcx + pw->w - 2 && my_ >= pcy && my_ < pw->y + pw->h - 1) {
	            pn_click(mx_, my_, pcx, pcy);
	            goto done_click;
	        }
	    }

	    if (ms_win_id >= 0 && windows[ms_win_id].active && !windows[ms_win_id].minimized) {
	        Window *mw = &windows[ms_win_id];
	        int mcx = mw->x + 1;
	        int mcy = mw->y + TITLEBAR_H + 1;
	        int mcw = mw->w - 2;
	        int mch = mw->h - TITLEBAR_H - 2;
		if (mx_ >= mcx && mx_ < mcx + mcw && my_ >= mcy && my_ < mcy + mch) {
	            // Verifica se clicou no smile
	            int smile_x = mcx + (mcw / 2) - 10;
	            int smile_y = mcy + 6;
	            if (mx_ >= smile_x && mx_ < smile_x + 20 && my_ >= smile_y && my_ < smile_y + 20) {
	                ms_init();
	                ms_flush_now();
	                goto done_click;
	            }
	            // Botao de nivel: passa pro proximo
	            if (ms_level_hit(mx_, my_, mcx, mcy)) {
	                ms_set_level(ms_level() + 1);
	                ms_apply_level();
	                goto done_click;
	            }
	            // Caso contrário, processa a célula
	            ms_click(mx_, my_, mcx, mcy, mcw, mch, 0);
	            ms_flush_now();
	            goto done_click;
	        }
	    }

            // 5.4. Janelinha de nome: os botoes OK / Cancelar
            if (nb_click(mx_, my_)) goto done_click;

            // 5.5. Clique em link dentro do navegador
            if (br_win_id >= 0 && windows[br_win_id].active && !windows[br_win_id].minimized) {
                Window *bw = &windows[br_win_id];
                int bcx = bw->x + 1;
                int bcy = bw->y + TITLEBAR_H + 1;
                int bcw = bw->w - 2;
                int bch = bw->h - TITLEBAR_H - 2;
                if (mx_ >= bcx && mx_ < bcx + bcw && my_ >= bcy && my_ < bcy + bch) {
                    int bres = browser_click(mx_, my_, bcx, bcy, bcw, bch);
                    if (bres != BR_REDRAW_NONE) {
                        if (bres == BR_REDRAW_FULL) {
                            const char *pt = browser_page_title();
                            balloon_set_title(br_win_id, pt ? pt : "Browser");
                            balloon_redraw();
                        } else {
                            cursor_erase();
                            if (bres == BR_REDRAW_URL) browser_draw_url(bcx, bcy, bcw);
                            else                       br_draw_content_fast(bcx, bcy, bcw, bch);
                            cursor_draw(mx_, my_);
                        }
                        goto done_click;
                    }
                }
            }

            // 6. Clique na área de conteúdo do explorador de arquivos
            if (fexp_win_id >= 0 && windows[fexp_win_id].active) {
                Window *w = &windows[fexp_win_id];
                int cx = mx_ - (w->x + 1);
                int cy = my_ - (w->y + TITLEBAR_H + 1);
                if (cx >= 0 && cx < w->w - 2 && cy >= 0 && cy < w->h - TITLEBAR_H - 2) {
                    int cw_ = w->w - 2, ch_ = w->h - TITLEBAR_H - 2;
                    int vis_, sbx_, sby_, sbh_;
                    fx_geom(cw_, ch_, &vis_, &sbx_, &sby_, &sbh_);
                    int np = ui_scrollbar_click(sbx_, sby_, sbh_, fexp.entry_count, vis_, fexp.scroll, cx, cy);
                    if (np >= 0) {                                   // clicou na barra de rolagem
                        if (np != fexp.scroll) { int os_ = fexp.scroll; fexp.scroll = np; fx_list_scrolled(os_); }
                        goto done_click;
                    }
                    {
                        char chip = fx_chip_at(cw_, cx, cy);
                        if (chip) { fexp_set_drive(chip); fx_inv_all(); goto done_click; }
                    }
                    {
                        int real_idx = fx_row_at(cw_, ch_, cx, cy);
                        if (real_idx >= 0) {
                            if (fexp.selected != real_idx) {            // so as duas linhas e o nome embaixo
                                int old_sel = fexp.selected;
                                fexp.msg[0] = 0;
                                fexp.selected = real_idx;
                                fx_inv_row(old_sel);
                                fx_inv_row(real_idx);
                                fx_inv_status_sel();
                            }
                            int now = timer_get_ticks();
                            if (last_click_idx == real_idx && (now - last_click_time) < 1500) {
                                fx_activate(real_idx);
                            }
                            last_click_time = now;
                            last_click_idx = real_idx;
                            goto done_click;
                        }
                    }
                }
            }
            done_click:;
            fx_flush();                       // pinta o que o clique deixou sujo no explorador
        }                    // ← fecha o if (btn & BTN_LEFT)

	// ---- Arrastar janela (só move o contorno; commit no soltar) ----
	if (drag_id >= 0 && (btn & MOUSE_BTN_LEFT) &&
	    !windows[drag_id].maximized) {

	    int nx = mx_ - drag_ox;
	    int ny = my_ - drag_oy;
	    if (nx < 0) nx = 0;
	    if (ny < MENUBAR_H) ny = MENUBAR_H;
	    if (nx + windows[drag_id].w > VGA12_W) nx = VGA12_W - windows[drag_id].w;
	    if (ny + windows[drag_id].h > VGA12_H) ny = VGA12_H - windows[drag_id].h;

	    cursor_erase();
	    if (nx != pending_x || ny != pending_y) {
	        pending_x = nx;
	        pending_y = ny;
	        outline_move_to(pending_x, pending_y, windows[drag_id].w, windows[drag_id].h);
	    }
	    cursor_draw(mx_, my_);
	}

	// ---- Redimensionar janela (só move o contorno; commit no soltar) ----
	if (resize_id >= 0 && (btn & MOUSE_BTN_LEFT) &&
	    !windows[resize_id].maximized) {

	    int nx = pending_x, nw = pending_w, nh = pending_h;
	    const Window *rw = &windows[resize_id];
	    const int mw = rw->min_w, mh = rw->min_h;           // protecao: nao encolhe alem disso

	    if (resize_left) {
	        // Arrasta pelo canto esquerdo: a borda direita fica parada, x e w mudam juntos
	        int right = rw->x + rw->w;
	        int new_x = mx_;
	        if (new_x < 0)            new_x = 0;
	        if (new_x > right - mw)   new_x = right - mw;   // nao deixa passar do minimo
	        nx = new_x;
	        nw = right - new_x;
	    } else {
	        // Arrasta pelo canto direito: so w e h mudam
	        nx = rw->x;
	        nw = mx_ + resize_ox - rw->x;
	        if (rw->x + nw > VGA12_W) nw = VGA12_W - rw->x;  // primeiro o limite da tela...
	        if (nw < mw)              nw = mw;               // ...depois o minimo (sempre cabe)
	    }
	    nh = my_ + resize_oy - rw->y;
	    if (rw->y + nh > VGA12_H) nh = VGA12_H - rw->y;
	    if (nh < mh)              nh = mh;

	    cursor_erase();
	    if (nx != pending_x || nw != pending_w || nh != pending_h) {     // so mexe o contorno se mudou
	        pending_x = nx; pending_w = nw; pending_h = nh;
	        outline_move_to(pending_x, rw->y, pending_w, pending_h);
	    }
	    cursor_draw(mx_, my_);
	}

	// ---- Arrastar ícone (preview em cell; commit no soltar) ----
	if (icon_press_id >= 0 && (btn & MOUSE_BTN_LEFT)) {
	    int dx = mx_ - icon_press_mx, dy = my_ - icon_press_my;
	    if (!icon_dragging &&
	        (dx > ICON_DRAG_THRESHOLD || dx < -ICON_DRAG_THRESHOLD ||
	         dy > ICON_DRAG_THRESHOLD || dy < -ICON_DRAG_THRESHOLD)) {
	        icon_dragging = 1;
	        icon_drag_col = dicons[icon_press_id].col;
	        icon_drag_row = dicons[icon_press_id].row;
	        cursor_erase();
	        int cx, cy; grid_cell_pixel_pos(icon_drag_col, icon_drag_row, &cx, &cy);
	        outline_move_to(cx - 2, cy - 2, ICON_IMG_W + 4, ICON_TOTAL_H + 4);
	        cursor_draw(mx_, my_);
	    }
	    if (icon_dragging) {
	        int col = (mx_ - ICON_START_X) / ICON_STRIDE;
	        int row = (my_ - ICON_START_Y) / ICON_TOTAL_H;
	        if (col < 0) col = 0; if (col >= GRID_COLS) col = GRID_COLS - 1;
	        if (row < 0) row = 0; if (row >= GRID_ROWS) row = GRID_ROWS - 1;
	        if (col != icon_drag_col || row != icon_drag_row) {
	            icon_drag_col = col; icon_drag_row = row;
	            cursor_erase();
	            int cx, cy; grid_cell_pixel_pos(col, row, &cx, &cy);
	            outline_move_to(cx - 2, cy - 2, ICON_IMG_W + 4, ICON_TOTAL_H + 4);
	            cursor_draw(mx_, my_);
	        }
	    }
	}

	// ---- Botão solto: commit único da posição/tamanho pendente ----
	if (!(btn & MOUSE_BTN_LEFT) && (btn_prev & MOUSE_BTN_LEFT)) {
	    if (drag_id >= 0) {
	        outline_clear();
	        int ox, oy, ow, oh; win_area(drag_id, &ox, &oy, &ow, &oh);    // onde estava
	        windows[drag_id].x = pending_x;
	        windows[drag_id].y = pending_y;
	        if (ox != pending_x || oy != pending_y) {
	            int nx_, ny_, nw_, nh_; win_area(drag_id, &nx_, &ny_, &nw_, &nh_);   // onde ficou
	            redraw_exposed(ox, oy, ow, oh, nx_, ny_, nw_, nh_);   // descobre so o que ficou livre
	            redraw_win_area(drag_id);                             // e pinta a janela no lugar novo
	        }
	        drag_id = -1;
	    }
	    if (resize_id >= 0) {
	        outline_clear();
	        int ox, oy, ow, oh; win_area(resize_id, &ox, &oy, &ow, &oh);
	        if (ox != pending_x || windows[resize_id].w != pending_w || windows[resize_id].h != pending_h) {
	            windows[resize_id].x = pending_x;
	            windows[resize_id].w = pending_w;
	            windows[resize_id].h = pending_h;
	            int nx_, ny_, nw_, nh_; win_area(resize_id, &nx_, &ny_, &nw_, &nh_);
	            redraw_exposed(ox, oy, ow, oh, nx_, ny_, nw_, nh_);   // so o que ficou livre (ao encolher)
	            redraw_win_area(resize_id);                           // e a janela no tamanho novo
	        }
	        resize_id = -1;
	    }
	    if (icon_press_id >= 0) {
	        if (icon_dragging) {
	            outline_clear();
	            if (!grid_cell_occupied(icon_drag_col, icon_drag_row, icon_press_id)) {
	                dicons[icon_press_id].col = icon_drag_col;
	                dicons[icon_press_id].row = icon_drag_row;
	                desktop_icons_save();
	            }
	            icon_selected = -1;
	            icon_last_clicked = -1;
	            balloon_redraw();
	        } else {
	            // Não foi arrasto — trata como clique (seleciona / abre na 2a vez)
	            int di = icon_press_id;
	            if (di == icon_last_clicked) {
	                icon_selected     = -1;
	                icon_last_clicked = -1;
	                if (dicons[di].kind == ICON_KIND_BUILTIN) {
	                    icon_open_window(dicons[di].builtin_idx);
	                    redraw_icon_area(di);                       // tira o destaque do icone
	                } else {
	                    run_program_silent(dicons[di].path);
	                    balloon_redraw();                           // o programa pode ter mexido na tela
	                }
	            } else {
	                int old = icon_selected;
	                icon_selected     = di;
	                icon_last_clicked = di;
	                redraw_icon_area(old);
	                redraw_icon_area(di);
	            }
	        }
	        icon_press_id = -1;
	        icon_dragging = 0;
	    }
	}

	// ---- Move cursor ----
	if (drag_id < 0) {
	    cursor_erase();
	    cursor_draw(mx_, my_);
	}
        btn_prev = btn;
    }
}
