// ui.c — pecinhas de interface (veja ui.h)
#include "ui.h"
#include "vga12h.h"
#include <stdint.h>

void ui_bevel(int x, int y, int w, int h, uint8_t fill, int raised) {
    uint8_t tl = raised ? UI_LIGHT : UI_DARK;
    uint8_t br = raised ? UI_DARK  : UI_LIGHT;
    vga12h_rect (x, y, w, h, fill);
    vga12h_hline(x, y, w, tl);          vga12h_vline(x, y, h, tl);
    vga12h_hline(x, y + h - 1, w, br);  vga12h_vline(x + w - 1, y, h, br);
}

void ui_field(int x, int y, int w, int h) {
    // contorno de fora: sombra em cima/esquerda, luz embaixo/direita
    vga12h_hline(x, y, w, UI_DARK);          vga12h_vline(x, y, h, UI_DARK);
    vga12h_hline(x, y + h - 1, w, UI_LIGHT); vga12h_vline(x + w - 1, y, h, UI_LIGHT);
    // de dentro: preto em cima/esquerda, cinza claro embaixo/direita
    vga12h_hline(x + 1, y + 1, w - 2, UI_TEXT);        vga12h_vline(x + 1, y + 1, h - 2, UI_TEXT);
    vga12h_hline(x + 1, y + h - 2, w - 2, UI_BG);      vga12h_vline(x + w - 2, y + 1, h - 2, UI_BG);
    vga12h_rect (x + 2, y + 2, w - 4, h - 4, UI_FIELD);
}

void ui_button(int x, int y, int w, int h, const char *label, int pressed) {
    vga12h_rect  (x, y, w, h, UI_TEXT);                      // contorno preto
    ui_bevel(x + 1, y + 1, w - 2, h - 2, UI_BG, !pressed);
    int tx = x + (w - vga12h_textpx(label)) / 2 + (pressed ? 1 : 0);
    int ty = y + h / 2 - 5 + (pressed ? 1 : 0);
    vga12h_text_tr(tx, ty, label, UI_TEXT);
}

void ui_hsep(int x, int y, int w) {
    vga12h_hline(x, y,     w, UI_DARK);
    vga12h_hline(x, y + 1, w, UI_LIGHT);
}

void ui_group(int x, int y, int w, int h, const char *title) {
    int ty = y + 4;                                          // a moldura passa no meio do texto
    // moldura gravada: linha escura por fora e linha clara deslocada 1 pixel
    vga12h_hline(x, ty, w - 1, UI_DARK);              vga12h_vline(x, ty, h - 4, UI_DARK);
    vga12h_hline(x, y + h - 1, w - 1, UI_DARK);       vga12h_vline(x + w - 2, ty, h - 4, UI_DARK);
    vga12h_hline(x + 1, ty + 1, w - 2, UI_LIGHT);     vga12h_vline(x + 1, ty + 1, h - 4, UI_LIGHT);
    vga12h_hline(x + 1, y + h, w - 1, UI_LIGHT);      vga12h_vline(x + w - 1, ty, h - 3, UI_LIGHT);
    if (title && title[0]) {
        int tw = vga12h_textpx(title);
        vga12h_rect(x + 6, y, tw + 6, 12, UI_BG);            // apaga a moldura atras do titulo
        vga12h_text_tr(x + 9, y, title, UI_TEXT);
    }
}

void ui_label(int x, int y, const char *s, uint8_t fg) {
    vga12h_text_tr(x, y - 1, s, fg);
}

void ui_status(int x, int y, int w, int h, const char *s) {
    vga12h_rect (x, y, w, h, UI_BG);
    vga12h_hline(x, y, w, UI_DARK);          vga12h_vline(x, y, h, UI_DARK);
    vga12h_hline(x, y + h - 1, w, UI_LIGHT); vga12h_vline(x + w - 1, y, h, UI_LIGHT);
    vga12h_text_tr(x + 4, y + h / 2 - 5, s, UI_TEXT);
}

void ui_led(int x, int y, uint8_t color) {
    // disco de 8x8 com contorno preto e um brilhinho
    vga12h_hline(x + 2, y,     4, UI_TEXT);
    vga12h_hline(x + 2, y + 7, 4, UI_TEXT);
    vga12h_vline(x,     y + 2, 4, UI_TEXT);
    vga12h_vline(x + 7, y + 2, 4, UI_TEXT);
    vga12h_pixel(x + 1, y + 1, UI_TEXT); vga12h_pixel(x + 6, y + 1, UI_TEXT);
    vga12h_pixel(x + 1, y + 6, UI_TEXT); vga12h_pixel(x + 6, y + 6, UI_TEXT);
    vga12h_rect (x + 1, y + 2, 6, 4, color);
    vga12h_rect (x + 2, y + 1, 4, 6, color);
    vga12h_pixel(x + 2, y + 2, UI_LIGHT);
}

void ui_arrow(int cx, int cy, int dir, uint8_t c) {
    for (int i = 0; i < 4; i++) {
        switch (dir) {
        case 0: vga12h_hline(cx - i, cy - 2 + i, i * 2 + 1, c); break;   // cima
        case 1: vga12h_hline(cx - i, cy + 2 - i, i * 2 + 1, c); break;   // baixo
        case 2: vga12h_vline(cx - 2 + i, cy - i, i * 2 + 1, c); break;   // esquerda
        default: vga12h_vline(cx + 2 - i, cy - i, i * 2 + 1, c); break;  // direita
        }
    }
}

// Geometria do polegar: devolve y e altura dentro da trilha [ty, ty+th)
static void sb_thumb(int ty, int th, int total, int vis, int pos, int *py, int *ph) {
    int h = (total > 0) ? th * vis / total : th;
    if (h < 10) h = 10;
    if (h > th) h = th;
    int range = total - vis;
    int off = (range > 0) ? (th - h) * pos / range : 0;
    *py = ty + off; *ph = h;
}

void ui_scrollbar(int x, int y, int h, int total, int vis, int pos) {
    int ty = y + UI_SB_W, th = h - UI_SB_W * 2;              // trilha entre as duas setas
    vga12h_rect_dither(x, ty, UI_SB_W, th, UI_BG, UI_LIGHT, 8);
    ui_bevel(x, y, UI_SB_W, UI_SB_W, UI_BG, 1);
    ui_arrow(x + UI_SB_W / 2, y + UI_SB_W / 2, 0, UI_TEXT);
    ui_bevel(x, y + h - UI_SB_W, UI_SB_W, UI_SB_W, UI_BG, 1);
    ui_arrow(x + UI_SB_W / 2, y + h - UI_SB_W / 2, 1, UI_TEXT);
    if (total > vis && th > 12) {                            // so tem polegar se tem o que rolar
        int py, ph; sb_thumb(ty, th, total, vis, pos, &py, &ph);
        ui_bevel(x, py, UI_SB_W, ph, UI_BG, 1);
    }
}

int ui_scrollbar_click(int x, int y, int h, int total, int vis, int pos, int mx, int my) {
    if (mx < x || mx >= x + UI_SB_W || my < y || my >= y + h) return -1;
    int max = total - vis; if (max < 0) max = 0;
    int ty = y + UI_SB_W, th = h - UI_SB_W * 2;
    int np = pos;
    if (my < ty)                np = pos - 1;                // seta de cima
    else if (my >= ty + th)     np = pos + 1;                // seta de baixo
    else {
        int py, ph; sb_thumb(ty, th, total, vis, pos, &py, &ph);
        if (my < py)            np = pos - vis;              // trilha acima do polegar: uma pagina
        else if (my >= py + ph) np = pos + vis;              // ...abaixo
    }
    if (np < 0) np = 0;
    if (np > max) np = max;
    return np;
}
