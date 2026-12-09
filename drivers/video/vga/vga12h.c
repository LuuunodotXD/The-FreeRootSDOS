// vga12h.c — primitivas de desenho em modo 12h (640×480, 16 cores)
//
// Modo planar VGA:
//   - VRAM em 0xA0000; largura = 80 bytes/linha (640 pixels / 8 bits)
//   - Pixel (x,y): byte = 0xA0000 + y*80 + x/8; bit = 7 - (x%8)
//   - Escrita usa Set/Reset + Enable Set/Reset para preencher todos os planos
//     com a cor desejada, controlando quais bits são afetados via Bit Mask.
//   - Latch read antes de cada write é obrigatório para bytes parciais (bit
//     mask != 0xFF) porque os bits não selecionados vêm do latch.
//   - Para bytes inteiros (bit mask 0xFF + enable set/reset 0x0F) o latch
//     não interfere; o read é omitido nesse caso para melhor performance.

#include "vga12h.h"
#include "font8x8.h"
#include "font8x16.h"
#include "fontui.h"
#include "io.h"
#include <stdint.h>

#define VRAM            ((volatile uint8_t *)0xA0000)
#define BYTES_PER_ROW   80   // 640 / 8

// ----------------------------------------------------------------
// Area de recorte (clip): tudo que e desenhado fora dela e ignorado. O Balloon usa isso
// pra repintar so um pedaco da tela (ex.: onde uma janela fechou) sem mexer no resto,
// em vez de redesenhar a tela inteira a cada clique. x1/y1 sao exclusivos.
// ----------------------------------------------------------------
static int clip_x0 = 0, clip_y0 = 0, clip_x1 = VGA12_W, clip_y1 = VGA12_H;

void vga12h_set_clip(int x, int y, int w, int h) {
    int x1 = x + w, y1 = y + h;
    if (x  < 0) x  = 0;
    if (y  < 0) y  = 0;
    if (x1 > VGA12_W) x1 = VGA12_W;
    if (y1 > VGA12_H) y1 = VGA12_H;
    if (x1 < x) x1 = x;
    if (y1 < y) y1 = y;
    clip_x0 = x; clip_y0 = y; clip_x1 = x1; clip_y1 = y1;
}

void vga12h_clip_reset(void) {
    clip_x0 = 0; clip_y0 = 0; clip_x1 = VGA12_W; clip_y1 = VGA12_H;
}

// ----------------------------------------------------------------
// Helpers de registradores
//
// outw(porta, indice | valor << 8) grava indice e valor num OUT so (as portas 3CE/3CF e
// 3C4/3C5 sao vizinhas). Menos instrucoes OUT que dois outb; na ISA de 8 bits o barramento
// ainda faz dois ciclos, mas a CPU nao paga a instrucao duas vezes.
// ----------------------------------------------------------------
static inline void gcw (uint8_t idx, uint8_t v) { outw(0x3CE, (uint16_t)((v << 8) | idx)); }
static inline void seqw(uint8_t idx, uint8_t v) { outw(0x3C4, (uint16_t)((v << 8) | idx)); }

// Configura Set/Reset para cor sólida em todos os planos.
// Todos os writes subsequentes usam essa cor para os bits selecionados.
static inline void gc_solid(uint8_t c) {
    gcw(0, c & 0x0F);      // Set/Reset = cor
    gcw(1, 0x0F);          // Enable Set/Reset: todos os planos
}

// Restaura GC ao estado passivo (sem Set/Reset, bit mask total).
static inline void gc_restore(void) {
    gcw(1, 0x00);          // desabilita Set/Reset
    gcw(8, 0xFF);          // Bit Mask = todos os bits
}

// Escreve um byte parcial na VRAM usando latch + máscara de bits.
// Requer gc_solid() configurado antes.
static inline void put_masked(volatile uint8_t *p, uint8_t mask) {
    gcw(8, mask);
    (void)*p; // latch read — necessário para bits fora da máscara
    *p = 0xFF;
}

// Reverte os bits de um byte (bit k → bit 7-k).
// Necessário porque font8x8_data tem bit0=pixel esquerdo,
// mas VGA modo 12h usa bit7=pixel esquerdo.
static inline uint8_t bitrev8(uint8_t b) {
    b = (uint8_t)(((b & 0xF0u) >> 4) | ((b & 0x0Fu) << 4));
    b = (uint8_t)(((b & 0xCCu) >> 2) | ((b & 0x33u) << 2));
    b = (uint8_t)(((b & 0xAAu) >> 1) | ((b & 0x55u) << 1));
    return b;
}

// Grava 0xFF em n bytes seguidos da VRAM (com Set/Reset ativo isso pinta a cor escolhida).
// Em dwords quando da: numa placa de 16 ou 32 bits sao 1/2 ou 1/4 dos acessos; numa ISA de
// 8 bits o barramento quebra em bytes e o custo e igual, so a CPU trabalha menos.
static inline void fill_run(volatile uint8_t *p, int n) {
    while (n > 0 && ((uintptr_t)p & 3)) { *p++ = 0xFF; n--; }
    volatile uint32_t *q = (volatile uint32_t *)p;
    for (; n >= 4; n -= 4) *q++ = 0xFFFFFFFFu;
    p = (volatile uint8_t *)q;
    while (n-- > 0) *p++ = 0xFF;
}

void vga12h_rect(int x, int y, int w, int h, uint8_t c);   // usado por vga12h_clear

// ----------------------------------------------------------------
// Pixel único
// ----------------------------------------------------------------
void vga12h_pixel(int x, int y, uint8_t c) {
    if (x < clip_x0 || x >= clip_x1 || y < clip_y0 || y >= clip_y1) return;
    gc_solid(c);
    put_masked(VRAM + (uint32_t)y * BYTES_PER_ROW + (x >> 3),
               (uint8_t)(0x80 >> (x & 7)));
    gc_restore();
}

// ----------------------------------------------------------------
// Clear (preenche a tela inteira)
// ----------------------------------------------------------------
void vga12h_clear(uint8_t c) {
    if (clip_x0 != 0 || clip_y0 != 0 || clip_x1 != VGA12_W || clip_y1 != VGA12_H) {
        vga12h_rect(clip_x0, clip_y0, clip_x1 - clip_x0, clip_y1 - clip_y0, c);
        return;
    }
    gc_solid(c);
    // Bit mask 0xFF + Enable Set/Reset 0x0F → latch read desnecessário
    fill_run(VRAM, VGA12_H * BYTES_PER_ROW);
    gc_restore();
}

// ----------------------------------------------------------------
// Linhas e retângulos. As versoes *_raw assumem gc_solid() ja feito, mascara em 0xFF
// e fazem o recorte; as publicas montam e desmontam o estado uma vez.
// ----------------------------------------------------------------
static void hline_raw(int x, int y, int len) {
    if (len <= 0) return;
    if (y < clip_y0 || y >= clip_y1) return;
    if (x < clip_x0) { len -= clip_x0 - x; x = clip_x0; }
    if (x >= clip_x1) return;
    if (x + len > clip_x1) len = clip_x1 - x;
    if (len <= 0) return;

    int x1 = x + len - 1;
    int b0 = x  >> 3;
    int b1 = x1 >> 3;
    volatile uint8_t *row = VRAM + (uint32_t)y * BYTES_PER_ROW;

    if (b0 == b1) {
        // Span inteiro dentro de um único byte
        uint8_t mask = (uint8_t)((0xFF >> (x & 7)) & (0xFF << (7 - (x1 & 7))));
        put_masked(row + b0, mask);
        gcw(8, 0xFF);
        return;
    }
    // Byte parcial esquerdo (somente se x não está alinhado a 8)
    if (x & 7) {
        put_masked(row + b0, (uint8_t)(0xFF >> (x & 7)));
        b0++;
        gcw(8, 0xFF);
    }
    // Bytes inteiros — sem latch read (cobertura total)
    int full_r = ((x1 & 7) == 7);                  // ultimo byte tambem inteiro?
    int bend = full_r ? b1 + 1 : b1;
    fill_run(row + b0, bend - b0);
    // Byte parcial direito
    if (!full_r) {
        put_masked(row + b1, (uint8_t)(0xFF << (7 - (x1 & 7))));
        gcw(8, 0xFF);
    }
}

static void vline_raw(int x, int y, int len) {
    if (x < clip_x0 || x >= clip_x1) return;
    if (y < clip_y0) { len -= clip_y0 - y; y = clip_y0; }
    if (y + len > clip_y1) len = clip_y1 - y;
    if (len <= 0) return;

    gcw(8, (uint8_t)(0x80 >> (x & 7)));
    volatile uint8_t *p = VRAM + (uint32_t)y * BYTES_PER_ROW + (x >> 3);
    for (int i = 0; i < len; i++, p += BYTES_PER_ROW) {
        (void)*p;
        *p = 0xFF;
    }
    gcw(8, 0xFF);
}

void vga12h_hline(int x, int y, int len, uint8_t c) {
    gc_solid(c);
    hline_raw(x, y, len);
    gc_restore();
}

void vga12h_vline(int x, int y, int len, uint8_t c) {
    gc_solid(c);
    vline_raw(x, y, len);
    gc_restore();
}

// ----------------------------------------------------------------
// Retângulo cheio. O setup do GC e feito uma vez. Os bytes inteiros vao direto (so escrita).
// Os bytes das pontas (x nao alinhado) precisam do latch; em vez de trocar a mascara a cada
// linha, uma passada por coluna de ponta: mascara uma vez, leitura + escrita por linha.
// ----------------------------------------------------------------
void vga12h_rect(int x, int y, int w, int h, uint8_t c) {
    if (w <= 0 || h <= 0) return;
    if (y < clip_y0)     { h -= clip_y0 - y; y = clip_y0; }
    if (y + h > clip_y1) { h = clip_y1 - y; }
    if (x < clip_x0)     { w -= clip_x0 - x; x = clip_x0; }
    if (x + w > clip_x1) { w = clip_x1 - x; }
    if (w <= 0 || h <= 0) return;

    int x1    = x + w - 1;
    int b0    = x  >> 3;
    int b1    = x1 >> 3;
    int lbits = x  & 7;
    int rbits = (x1 + 1) & 7; // 0 = borda direita alinhada

    gc_solid(c);

    if (b0 == b1 && !(lbits == 0 && rbits == 0)) {
        // === Byte único por linha (largura ≤ 8 px) ===
        uint8_t mask = (uint8_t)((0xFF >> lbits) &
                                  (rbits ? (0xFF << (8 - rbits)) : 0xFF));
        gcw(8, mask);
        volatile uint8_t *p = VRAM + (uint32_t)y * BYTES_PER_ROW + b0;
        for (int row = 0; row < h; row++, p += BYTES_PER_ROW) { (void)*p; *p = 0xFF; }
    } else {
        int full0 = lbits ? (b0 + 1) : b0;          // bytes inteiros: [full0, full1)
        int full1 = rbits ?  b1      : (b1 + 1);
        if (full0 < full1) {
            volatile uint8_t *base = VRAM + (uint32_t)y * BYTES_PER_ROW;
            for (int row = 0; row < h; row++, base += BYTES_PER_ROW)
                fill_run(base + full0, full1 - full0);
        }
        if (lbits) {
            gcw(8, (uint8_t)(0xFF >> lbits));
            volatile uint8_t *p = VRAM + (uint32_t)y * BYTES_PER_ROW + b0;
            for (int row = 0; row < h; row++, p += BYTES_PER_ROW) { (void)*p; *p = 0xFF; }
        }
        if (rbits) {
            gcw(8, (uint8_t)(0xFF << (8 - rbits)));
            volatile uint8_t *p = VRAM + (uint32_t)y * BYTES_PER_ROW + b1;
            for (int row = 0; row < h; row++, p += BYTES_PER_ROW) { (void)*p; *p = 0xFF; }
        }
    }

    gc_restore();
}

void vga12h_border(int x, int y, int w, int h, uint8_t c) {
    gc_solid(c);                       // uma configuracao para as quatro bordas
    hline_raw(x,         y,         w);
    hline_raw(x,         y + h - 1, w);
    vline_raw(x,         y,         h);
    vline_raw(x + w - 1, y,         h);
    gc_restore();
}

// ----------------------------------------------------------------
// Texto: desenhista de "trechos" (runs).
//
// Um trecho e uma sequencia de letras lado a lado, com a mesma cor. Em vez de desenhar
// letra por letra (cada uma refazendo mascara de bits, Set/Reset e leitura de latch por
// byte), montamos a linha inteira do trecho na memoria e gravamos de uma vez:
//
//   - Com fundo (bg opaco): para cada plano da placa o byte final e uma de quatro coisas:
//     tudo 0, tudo 1, o desenho da letra ou o inverso dele (depende dos bits de fg e bg
//     naquele plano). Planos que recebem o mesmo valor sao gravados juntos (Map Mask), e
//     os bytes inteiros do meio vao direto, sem ler a VRAM e sem mexer em mascara.
//     So os dois bytes das pontas (cobertos pela metade) precisam do latch.
//   - Sem fundo (transparente): modo de escrita 3 da VGA; o proprio dado da CPU serve de
//     mascara, entao so ha um read + um write por byte e nenhum outb por byte.
// ----------------------------------------------------------------
typedef struct {
    const void *rows;   // linhas do desenho
    uint8_t     w;      // largura em pixels (1..16)
    uint8_t     kind;   // 0 = uint8 bit0 a esquerda (fonte 8x8), 1 = uint8 bit7 a esquerda, 2 = uint16 bit15 a esquerda
} Glyph;

#define RUN_MAX_ROWS   16
#define RUN_MAX_BYTES  90
static uint8_t run_lb[RUN_MAX_ROWS][RUN_MAX_BYTES];

static inline uint16_t glyph_bits(const Glyph *g, int r) {
    uint16_t b;
    switch (g->kind) {
    case 0:  b = (uint16_t)(bitrev8(((const uint8_t  *)g->rows)[r]) << 8); break;
    case 1:  b = (uint16_t)(((const uint8_t  *)g->rows)[r] << 8);          break;
    default: b = ((const uint16_t *)g->rows)[r];                           break;
    }
    return (uint16_t)(b & (uint16_t)(0xFFFFu << (16 - g->w)));             // so os w pontos da celula
}

// Desenha 'n' letras (todas dentro da area de recorte) em (x, y), altura h.
static void run_draw(int x, int y, int h, const Glyph *gl, int n, uint8_t fg, uint8_t bg) {
    int s = x & 7, W = 0;
    for (int i = 0; i < n; i++) W += gl[i].w;
    int nb = (s + W + 7) >> 3;
    int tr = (bg == VGA12_TRANSPARENT);

    // 1) monta as linhas: pontos da letra espalhados a partir do bit s
    for (int r = 0; r < h; r++) {
        uint8_t *lb = run_lb[r];
        for (int k = 0; k < nb + 3; k++) lb[k] = 0;
        int pos = s;
        for (int i = 0; i < n; i++) {
            uint32_t v = ((uint32_t)glyph_bits(&gl[i], r) << 8) >> (pos & 7);
            int bi = pos >> 3;
            lb[bi]     |= (uint8_t)(v >> 16);
            lb[bi + 1] |= (uint8_t)(v >> 8);
            lb[bi + 2] |= (uint8_t)v;
            pos += gl[i].w;
        }
    }
    volatile uint8_t *top = VRAM + (uint32_t)y * BYTES_PER_ROW + (x >> 3);

    if (tr) {
        // Escrita modo 3: set/reset = cor, dado da CPU = quais pontos pintar.
        gcw(0, fg & 0x0F);
        gcw(5, 3);
        for (int r = 0; r < h; r++) {
            volatile uint8_t *p = top + (uint32_t)r * BYTES_PER_ROW;
            const uint8_t *lb = run_lb[r];
            for (int k = 0; k < nb; k++)
                if (lb[k]) { (void)p[k]; p[k] = lb[k]; }
        }
        gcw(5, 0);
        return;
    }

    // 2) com fundo: agrupa os planos que recebem o mesmo valor
    //    classe = (bit de fg no plano << 1) | bit de bg no plano:
    //    0 -> 0x00   1 -> ~desenho   2 -> desenho   3 -> 0xFF
    uint8_t gm[4] = { 0, 0, 0, 0 };
    for (int p = 0; p < 4; p++)
        gm[(((fg >> p) & 1) << 1) | ((bg >> p) & 1)] |= (uint8_t)(1 << p);
    int ngroups = 0, only = 0;
    for (int c = 0; c < 4; c++) if (gm[c]) { ngroups++; only = c; }

    uint8_t lm = (uint8_t)(0xFF >> s);
    int end = (s + W) & 7;
    uint8_t rm = end ? (uint8_t)(0xFF << (8 - end)) : 0xFF;
    int left_edge = 0, right_edge = 0; uint8_t ml = 0, mr = 0;
    if (nb == 1) { uint8_t mk = lm & rm; if (mk != 0xFF) { left_edge = 1; ml = mk; } }
    else {
        if (lm != 0xFF) { left_edge = 1; ml = lm; }
        if (rm != 0xFF) { right_edge = 1; mr = rm; }
    }
    int k0 = left_edge ? 1 : 0;
    int k1 = right_edge ? nb - 1 : nb;

    // bytes inteiros do meio: so escrita, nenhuma leitura
    if (k1 > k0) {
        for (int c = 0; c < 4; c++) {
            if (!gm[c]) continue;
            seqw(2, gm[c]);
            for (int r = 0; r < h; r++) {
                volatile uint8_t *p = top + (uint32_t)r * BYTES_PER_ROW;
                const uint8_t *lb = run_lb[r];
                if      (c == 2) for (int k = k0; k < k1; k++) p[k] = lb[k];
                else if (c == 1) for (int k = k0; k < k1; k++) p[k] = (uint8_t)~lb[k];
                else             for (int k = k0; k < k1; k++) p[k] = c ? 0xFF : 0x00;
            }
        }
    }

    // bytes das pontas: cobertos so em parte, precisam do latch para guardar o resto
    for (int side = 0; side < 2; side++) {
        if (side == 0 ? !left_edge : !right_edge) continue;
        int k = side == 0 ? 0 : nb - 1;
        gcw(8, side == 0 ? ml : mr);
        if (ngroups == 1) seqw(2, gm[only]);
        for (int r = 0; r < h; r++) {
            volatile uint8_t *p = top + (uint32_t)r * BYTES_PER_ROW + k;
            uint8_t g = run_lb[r][k];
            (void)*p;                                   // carrega o latch (os 4 planos)
            for (int c = 0; c < 4; c++) {
                if (!gm[c]) continue;
                if (ngroups > 1) seqw(2, gm[c]);
                *p = c == 3 ? 0xFF : c == 2 ? g : c == 1 ? (uint8_t)~g : 0x00;
            }
        }
        gcw(8, 0xFF);
    }
    seqw(2, 0x0F);
}

// Letra que cruza a borda da area de recorte: desenha ponto a ponto (lento, mas e raro).
// Assim nada vaza pra fora do pedaco que esta sendo repintado.
static void glyph_clipped(int x, int y, const Glyph *g, int h, uint8_t fg, uint8_t bg) {
    for (int r = 0; r < h; r++) {
        uint16_t bits = glyph_bits(g, r);
        for (int c = 0; c < g->w; c++) {
            if (bits & (0x8000u >> c)) vga12h_pixel(x + c, y + r, fg);
            else if (bg != VGA12_TRANSPARENT) vga12h_pixel(x + c, y + r, bg);
        }
    }
}

// Desenha uma sequencia de letras: as que cabem inteiras na area de recorte e estao lado a lado
// viram um trecho so; as que cruzam a borda vao ponto a ponto; as de fora sao ignoradas.
// get(i) devolve a letra i; adv e o avanco em x de cada uma (a largura da letra).
typedef struct { const char *s; int kind; } TextSrc;

static void glyph_for(char ch, int kind, Glyph *g, int *h) {
    int i = (unsigned char)ch;
    if (i < 32 || i > 126) i = (kind == 2) ? 32 : 32;
    if (kind == 0)      { g->rows = &font8x8_data [(i - 32) * 8];       g->w = 8;                 g->kind = 0; *h = 8;     }
    else if (kind == 1) { g->rows = &font8x16_data[(i - 32) * 16];      g->w = 8;                 g->kind = 1; *h = 16;    }
    else                { g->rows = &fontui_data  [(i - 32) * FUI_H];   g->w = fontui_w[i - 32];  g->kind = 2; *h = FUI_H; }
}

static void text_draw(int x, int y, const char *s, int kind, uint8_t fg, uint8_t bg) {
    Glyph run[RUN_MAX_BYTES - 8];
    int n = 0, h = 0, rx = 0;                 // rx = onde o trecho comeca
    int maxn = (int)(sizeof run / sizeof run[0]);
    for (; *s; s++) {
        Glyph g; int gh;
        glyph_for(*s, kind, &g, &gh);
        h = gh;
        int inside  = x >= clip_x0 && x + g.w <= clip_x1 && y >= clip_y0 && y + gh <= clip_y1;
        int outside = x + g.w <= clip_x0 || x >= clip_x1 || y + gh <= clip_y0 || y >= clip_y1;
        if (inside) {
            if (n == 0) rx = x;
            if (n < maxn) run[n++] = g;
            if (n == maxn) { run_draw(rx, y, h, run, n, fg, bg); n = 0; }
        } else {
            if (n) { run_draw(rx, y, h, run, n, fg, bg); n = 0; }
            if (!outside) glyph_clipped(x, y, &g, gh, fg, bg);
        }
        x += g.w;
    }
    if (n) run_draw(rx, y, h, run, n, fg, bg);
}

// ----------------------------------------------------------------
// Interface de texto
// ----------------------------------------------------------------
void vga12h_char(int x, int y, char ch, uint8_t fg, uint8_t bg) {
    char t[2] = { ch, 0 };
    text_draw(x, y, t, 0, fg, bg);
}

void vga12h_string(int x, int y, const char *s, uint8_t fg, uint8_t bg) {
    if (*s) text_draw(x, y, s, 0, fg, bg);
}

int vga12h_strpx(const char *s) { int n = 0; while (*s++) n += 8; return n; }

// Texto sem fundo (so os pontos da letra), pra escrever por cima de qualquer cor
void vga12h_string_tr(int x, int y, const char *s, uint8_t fg) {
    vga12h_string(x, y, s, fg, VGA12_TRANSPARENT);
}

void vga12h_mono16(int x, int y, const char *s, uint8_t fg, uint8_t bg) {
    if (*s) text_draw(x, y, s, 1, fg, bg);
}

int vga12h_textpx(const char *s) {
    int n = 0;
    for (; *s; s++) {
        int i = (unsigned char)*s;
        if (i < 32 || i > 126) i = 32;
        n += fontui_w[i - 32];
    }
    return n;
}

void vga12h_text(int x, int y, const char *s, uint8_t fg, uint8_t bg) {
    if (*s) text_draw(x, y, s, 2, fg, bg);
}

void vga12h_text_tr(int x, int y, const char *s, uint8_t fg) {
    vga12h_text(x, y, s, fg, VGA12_TRANSPARENT);
}

// ---------------------------------------------------------------- 
// Salva e restaura retângulo (usados pelo cursor 
// do mouse).//
// Save: lê plano por plano para reconstruir a cor 4-bit de cada pixel.
// Restore: reescreve pixel a pixel (velocidade aceitável para cursor pequeno).
// ----------------------------------------------------------------
// ----------------------------------------------------------------
// Salva e restaura retângulo (usados pelo cursor do mouse).
//
// Formato do buffer: 4 planos × BPR bytes × h linhas
//   onde BPR = ((w-1)/8) + 2  (bytes por linha, cobrindo qualquer alinhamento de x)
//
// Save: 1 outb de seleção de plano por plano → lê bytes inteiros da VRAM.
//   Era: (w × h × 4 planos × 2 outb) ≈ 3.700 outb para cursor 18×26.
//   Agora: apenas 4 × 2 = 8 outb para o cursor inteiro.
//
// Restore: Map Mask seleciona plano, write mode 0 grava bytes direto.
//   Mesma redução de outb.
//
// O buffer deve ter pelo menos VGA12H_SAVE_SIZE(w,h) bytes (definido em vga12h.h).
// ----------------------------------------------------------------
void vga12h_save(int x, int y, int w, int h, uint8_t *buf) {
    int b0  = x >> 3;                        // primeiro byte-coluna na VRAM
    int bpr = ((w - 1) >> 3) + 2;           // bytes por linha (cobre qualquer shift)
    for (int plane = 0; plane < 4; plane++) {
        outb(0x3CE, 0x04); outb(0x3CF, (uint8_t)plane); // Read Map Select
        for (int row = 0; row < h; row++) {
            int py = y + row;
            volatile uint8_t *src = VRAM + (uint32_t)py * BYTES_PER_ROW + b0;
            for (int b = 0; b < bpr; b++)
                *buf++ = ((unsigned)py < VGA12_H && b0 + b < BYTES_PER_ROW)
                          ? src[b] : 0;
        }
    }
    outb(0x3CE, 0x04); outb(0x3CF, 0x00); // restaura Read Map para plano 0
}

void vga12h_restore(int x, int y, int w, int h, const uint8_t *buf) {
    int b0  = x >> 3;
    int bpr = ((w - 1) >> 3) + 2;
    // Write mode 0 direto: desabilita Set/Reset, bit mask = tudo
    outb(0x3CE, 0x01); outb(0x3CF, 0x00);
    outb(0x3CE, 0x08); outb(0x3CF, 0xFF);
    for (int plane = 0; plane < 4; plane++) {
        outb(0x3C4, 0x02); outb(0x3C5, (uint8_t)(1 << plane)); // Map Mask = plano N
        for (int row = 0; row < h; row++) {
            int py = y + row;
            volatile uint8_t *dst = VRAM + (uint32_t)py * BYTES_PER_ROW + b0;
            for (int b = 0; b < bpr; b++) {
                if ((unsigned)py < VGA12_H && b0 + b < BYTES_PER_ROW) dst[b] = *buf;
                buf++;
            }
        }
    }
    outb(0x3C4, 0x02); outb(0x3C5, 0x0F); // Map Mask = todos os planos (estado normal)
}


// ----------------------------------------------------------------
// Memoria de video fora da tela.
//
// Cada plano tem 64 KB, e a tela de 640x480 usa so 38.400 bytes de cada um. O resto fica
// livre, invisivel, e serve de "gaveta" para guardar um pedaco da tela sem passar pela RAM.
// Copiar VRAM -> VRAM pelo latch (modo de escrita 1) move os 4 planos de uma vez: 1 leitura
// + 1 escrita por byte, contra 4 leituras (salvar) + 4 escritas (restaurar) no caminho pela RAM.
// Uma gaveta so: serve para o cursor do mouse, que e quem salva/restaura a cada movimento.
// ----------------------------------------------------------------
#define VSAVE_OFF   0xA000u            // 40.960: acima dos 38.400 bytes visiveis
#define VSAVE_MAX   1024               // bytes (por plano) que a gaveta comporta
static int vs_x, vs_y, vs_w, vs_h, vs_ok = 0;

void vga12h_vsave(int x, int y, int w, int h) {
    int b0 = x >> 3, bpr = ((w - 1) >> 3) + 2;
    vs_ok = 0;
    if (w <= 0 || h <= 0 || bpr * h > VSAVE_MAX) return;
    vs_x = x; vs_y = y; vs_w = w; vs_h = h; vs_ok = 1;
    volatile uint8_t *pool = VRAM + VSAVE_OFF;
    gcw(5, 1);                                         // escrita modo 1: grava os latches
    for (int row = 0; row < h; row++) {
        int py = y + row;
        if ((unsigned)py >= VGA12_H) continue;
        volatile uint8_t *src = VRAM + (uint32_t)py * BYTES_PER_ROW + b0;
        for (int b = 0; b < bpr; b++)
            if (b0 + b >= 0 && b0 + b < BYTES_PER_ROW) { (void)src[b]; pool[row * bpr + b] = 0; }
    }
    gcw(5, 0);
}

void vga12h_vrestore(void) {
    if (!vs_ok) return;
    int b0 = vs_x >> 3, bpr = ((vs_w - 1) >> 3) + 2;
    volatile uint8_t *pool = VRAM + VSAVE_OFF;
    gcw(5, 1);
    for (int row = 0; row < vs_h; row++) {
        int py = vs_y + row;
        if ((unsigned)py >= VGA12_H) continue;
        volatile uint8_t *dst = VRAM + (uint32_t)py * BYTES_PER_ROW + b0;
        for (int b = 0; b < bpr; b++)
            if (b0 + b >= 0 && b0 + b < BYTES_PER_ROW) { (void)pool[row * bpr + b]; dst[b] = 0; }
    }
    gcw(5, 0);
    vs_ok = 0;
}

// ----------------------------------------------------------------
// Rolagem vertical por latch: move um retangulo da tela pra cima (dy < 0) ou pra baixo
// (dy > 0) sem passar pela RAM. Pelo modo de escrita 1 cada byte vai com os 4 planos numa
// leitura + uma escrita. Os bytes inteiros do meio andam direto (rep movsb); as pontas
// parciais (quando x ou x+w nao caem na divisa de um byte) sao copiadas plano a plano com a
// mascara de bits, pra nao mexer nos pixels vizinhos. Serve pra qualquer x e qualquer w.
//
// As |dy| linhas que ficam livres no lado de onde o retangulo saiu NAO sao tocadas: quem
// chama repinta. Nao respeita o recorte (clip) e nao cuida do mouse: o chamador apaga o
// cursor antes e desenha depois, e garante que nada por cima do retangulo esta visivel.
// ----------------------------------------------------------------
static inline void vcopy(volatile uint8_t *d, const volatile uint8_t *s, int n) {
    __asm__ volatile ("cld; rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
}

void vga12h_scroll_v(int x, int y, int w, int h, int dy) {
    if (dy == 0 || w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (x + w > VGA12_W) w = VGA12_W - x;
    if (y < 0) { h += y; y = 0; }
    if (y + h > VGA12_H) h = VGA12_H - y;
    int ad = dy < 0 ? -dy : dy;
    if (w <= 0 || h <= ad) return;
    int n = h - ad;                                       // linhas que andam
    int b0 = x >> 3, b1 = (x + w - 1) >> 3;
    uint8_t lm = (uint8_t)(0xFF >> (x & 7));              // bits do retangulo no primeiro byte
    uint8_t rm = (uint8_t)(0xFF << (7 - ((x + w - 1) & 7)));   // ... e no ultimo
    int f0 = b0, f1 = b1;                                 // faixa de bytes inteiros
    uint8_t em0 = 0, em1 = 0;                             // mascaras das pontas parciais
    if (b0 == b1) {
        uint8_t m = (uint8_t)(lm & rm);
        if (m != 0xFF) { em0 = m; f0 = 1; f1 = 0; }       // um byte so e parcial: sem faixa inteira
    } else {
        if (lm != 0xFF) { em0 = lm; f0 = b0 + 1; }
        if (rm != 0xFF) { em1 = rm; f1 = b1 - 1; }
    }
    // ordem das linhas: pra cima copia de cima pra baixo; pra baixo, ao contrario (nao pisa na origem)
    int first = dy < 0 ? 0 : n - 1, step = dy < 0 ? 1 : -1;
    int so = dy < 0 ? ad : 0, dof = dy < 0 ? 0 : ad;      // deslocamento de linha da origem / do destino

    if (f0 <= f1) {
        seqw(2, 0x0F);
        gcw(5, 1);                                        // escrita modo 1: grava os latches
        for (int k = 0, i = first; k < n; k++, i += step) {
            volatile uint8_t *s = VRAM + (uint32_t)(y + so + i) * BYTES_PER_ROW + f0;
            volatile uint8_t *d = VRAM + (uint32_t)(y + dof + i) * BYTES_PER_ROW + f0;
            vcopy(d, s, f1 - f0 + 1);
        }
        gcw(5, 0);
    }
    if (em0 || em1) {
        gcw(1, 0x00);                                     // sem Set/Reset
        gcw(3, 0x00);                                     // funcao: substituir
        gcw(5, 0);
        for (int p = 0; p < 4; p++) {
            gcw(4, (uint8_t)p);                           // le o plano p
            seqw(2, (uint8_t)(1 << p));                   // e grava so nele
            for (int e = 0; e < 2; e++) {
                uint8_t m = e ? em1 : em0;
                if (!m) continue;
                int col = e ? b1 : b0;
                gcw(8, m);                                // so os bits do retangulo
                for (int k = 0, i = first; k < n; k++, i += step) {
                    volatile uint8_t *s = VRAM + (uint32_t)(y + so + i) * BYTES_PER_ROW + col;
                    volatile uint8_t *d = VRAM + (uint32_t)(y + dof + i) * BYTES_PER_ROW + col;
                    uint8_t v = *s;                       // dado do plano p na origem
                    (void)*d;                             // latch = o que ja esta no destino (os 4 planos)
                    *d = v;                               // bits da mascara: v; o resto: o latch
                }
            }
        }
        gcw(4, 0);
        seqw(2, 0x0F);
        gcw(8, 0xFF);
    }
}

// ----------------------------------------------------------------
// Carimbo de duas cores (cursor do mouse): 'a' e 'b' sao mapas de bits (bit 15 = esquerda,
// ate 16 de largura), um por linha. Pinta com a cor ca onde 'a' tem bit e cb onde 'b' tem bit;
// o resto fica como esta. Escrita modo 3: o dado da CPU e a mascara, sem mexer em Bit Mask.
// ----------------------------------------------------------------
static void stamp_pass(int x, int y, int h, const uint16_t *m, uint8_t col) {
    int s = x & 7, b0 = x >> 3;
    gcw(0, col & 0x0F);
    for (int r = 0; r < h; r++) {
        uint32_t v = ((uint32_t)m[r] << 8) >> s;
        uint8_t k0 = (uint8_t)(v >> 16), k1 = (uint8_t)(v >> 8), k2 = (uint8_t)v;
        volatile uint8_t *p = VRAM + (uint32_t)(y + r) * BYTES_PER_ROW + b0;
        if (k0) { (void)p[0]; p[0] = k0; }
        if (k1) { (void)p[1]; p[1] = k1; }
        if (k2) { (void)p[2]; p[2] = k2; }
    }
}

void vga12h_stamp(int x, int y, int w, int h,
                  const uint16_t *a, uint8_t ca, const uint16_t *b, uint8_t cb) {
    if (x + w <= clip_x0 || x >= clip_x1 || y + h <= clip_y0 || y >= clip_y1) return;
    if (x >= clip_x0 && x + w <= clip_x1 && y >= clip_y0 && y + h <= clip_y1 && w <= 16) {
        gcw(5, 3);
        stamp_pass(x, y, h, a, ca);
        stamp_pass(x, y, h, b, cb);
        gcw(5, 0);
        return;
    }
    // cruza a borda da area de recorte: ponto a ponto (raro)
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w && c < 16; c++) {
            if (a[r] & (0x8000u >> c))      vga12h_pixel(x + c, y + r, ca);
            else if (b[r] & (0x8000u >> c)) vga12h_pixel(x + c, y + r, cb);
        }
}

// ----------------------------------------------------------------
// Moldura "malha" (contorno de arrastar janela).
//
// Inverte (XOR com a cor 15) os pontos de um tabuleiro (x+y par) ao longo de uma moldura.
// Aparece sobre qualquer fundo, e desenhar de novo no mesmo lugar apaga: nao precisa
// salvar nem restaurar nada. A funcao de XOR do GC (registrador 3) faz a conta no hardware;
// a escrita precisa do latch, entao e 1 leitura + 1 escrita por byte.
// Quem chama deve esconder o cursor do mouse antes (senao o fundo guardado dele fica velho).
// ----------------------------------------------------------------
static void xor_cols(int pat, int row0, int h, int bx0, int bx1, int y) {
    if (!pat || bx0 > bx1) return;
    gcw(8, (uint8_t)pat);
    for (int r = row0; r < h; r += 2) {
        volatile uint8_t *p = VRAM + (uint32_t)(y + r) * BYTES_PER_ROW;
        for (int b = bx0; b <= bx1; b++) { (void)p[b]; p[b] = 0xFF; }
    }
}

// Um retangulo inteiro (ja dentro do recorte). Pressupoe XOR e Set/Reset ligados.
static void xor_rect(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (y < clip_y0)     { h -= clip_y0 - y; y = clip_y0; }
    if (y + h > clip_y1) { h = clip_y1 - y; }
    if (x < clip_x0)     { w -= clip_x0 - x; x = clip_x0; }
    if (x + w > clip_x1) { w = clip_x1 - x; }
    if (w <= 0 || h <= 0) return;

    int x1 = x + w - 1, b0 = x >> 3, b1 = x1 >> 3;
    int ml = 0xFF >> (x & 7), mr = (0xFF << (7 - (x1 & 7))) & 0xFF;
    for (int par = 0; par < 2; par++) {
        int pat  = par ? 0x55 : 0xAA;               // linha par: x par (bits 7,5,3,1); impar: o contrario
        int row0 = ((y & 1) == par) ? 0 : 1;        // primeira linha do retangulo com esta paridade
        if (b0 == b1) { xor_cols(pat & ml & mr, row0, h, b0, b0, y); continue; }
        int i0 = b0, i1 = b1;
        if (ml != 0xFF) { xor_cols(pat & ml, row0, h, b0, b0, y); i0++; }
        if (mr != 0xFF) { xor_cols(pat & mr, row0, h, b1, b1, y); i1--; }
        xor_cols(pat, row0, h, i0, i1, y);          // bytes do meio: padrao inteiro
    }
}

void vga12h_xor_frame(int x, int y, int w, int h, int t) {
    if (w <= 0 || h <= 0 || t <= 0) return;
    // Faixas sem sobreposicao (o XOR em dobro apagaria o canto):
    //   topo | meio: esquerda e direita | base
    int top_h  = t < h ? t : h;                      // altura do topo
    int bot_y  = y + (h - t > top_h ? h - t : top_h); // onde comeca a base
    int mid_y  = y + top_h;                          // o meio vai de mid_y ate bot_y
    int left_w = t < w ? t : w;
    int rgt_x  = x + (w - t > left_w ? w - t : left_w);

    gc_solid(0x0F);
    gcw(3, 0x18);                                    // funcao: XOR com o latch
    xor_rect(x, y, w, top_h);
    if (bot_y < y + h) xor_rect(x, bot_y, w, y + h - bot_y);
    if (bot_y > mid_y) {
        xor_rect(x, mid_y, left_w, bot_y - mid_y);
        if (rgt_x < x + w) xor_rect(rgt_x, mid_y, x + w - rgt_x, bot_y - mid_y);
    }
    gcw(3, 0x00);
    gc_restore();
}

// ----------------------------------------------------------------
// Retangulo com meio-tom (dither): mistura as cores a e b em 16 niveis.
// level 0 = so a, 16 = so b, no meio uma trama ordenada (matriz de Bayer 4x4)
// que o olho funde numa cor intermediaria. E assim que 16 cores viram um degrade.
// Primeiro pinta tudo com a; depois so os pixels da trama recebem b, com a
// mascara de bits (mesma tecnica das bordas parciais do vga12h_rect), entao nao
// precisa de nenhum buffer em memoria.
// ----------------------------------------------------------------
static const uint8_t bayer4[4][4] = {
    {  0,  8,  2, 10 },
    { 12,  4, 14,  6 },
    {  3, 11,  1,  9 },
    { 15,  7, 13,  5 },
};

void vga12h_rect_dither(int x, int y, int w, int h, uint8_t a, uint8_t b, int level) {
    if (level <= 0)  { vga12h_rect(x, y, w, h, a); return; }
    if (level >= 16) { vga12h_rect(x, y, w, h, b); return; }

    // recorte (o mesmo do vga12h_rect)
    if (w <= 0 || h <= 0) return;
    if (y < clip_y0)     { h -= clip_y0 - y; y = clip_y0; }
    if (y + h > clip_y1) { h = clip_y1 - y; }
    if (x < clip_x0)     { w -= clip_x0 - x; x = clip_x0; }
    if (x + w > clip_x1) { w = clip_x1 - x; }
    if (w <= 0 || h <= 0) return;

    int x1 = x + w - 1;
    int b0 = x >> 3, b1 = x1 >> 3;
    uint8_t ml = (uint8_t)(0xFF >> (x & 7));              // bits validos no primeiro byte
    uint8_t mr = (uint8_t)(0xFF << (7 - (x1 & 7)));       // ...e no ultimo
    int left_part, right_part, i0, i1;                    // bytes inteiros: [i0, i1)
    if (b0 == b1) {
        ml &= mr;                                         // um byte so: mascara da area toda
        left_part = (ml != 0xFF); right_part = 0;
        i0 = b0; i1 = left_part ? b0 : b0 + 1;            // 0xFF = byte inteiro
    } else {
        left_part  = (ml != 0xFF);
        right_part = (mr != 0xFF);
        i0 = b0 + (left_part ? 1 : 0);
        i1 = right_part ? b1 : b1 + 1;
    }

    // Matriz de Bayer: para cada linha, quais dos 4 pixels da trama recebem a cor b.
    // A trama repete a cada 4 pixels, entao o byte de trama e o mesmo ao longo da linha.
    for (int row = y; row < y + h; row++) {
        uint8_t m = 0;
        for (int k = 0; k < 4; k++)
            if (bayer4[row & 3][k] < level) m |= (uint8_t)(1 << (3 - k));
        uint8_t pb = (uint8_t)((m << 4) | m);
        volatile uint8_t *base = VRAM + (uint32_t)row * BYTES_PER_ROW;

        // 1) bytes inteiros: a sem leitura nem mascara por byte.
        //    O fundo e todo da cor 'a' e a trama e a mesma em todos eles. Grava UM byte de
        //    cor 'a', le de volta (o latch passa a guardar 'a' nos 4 planos) e depois cada
        //    escrita com Set/Reset = b e Bit Mask = trama mistura b (nos pontos da trama)
        //    com o latch (nos outros). Dois outw por linha em vez de dois outb por byte.
        if (i1 > i0) {
            gcw(1, 0x0F);                                  // Enable Set/Reset
            gcw(0, a);  gcw(8, 0xFF);
            base[i0] = 0xFF;                               // pinta um byte com 'a'
            (void)base[i0];                                // latch = 'a'
            gcw(0, b);  gcw(8, pb);
            for (int bx = i0; bx < i1; bx++) base[bx] = 0xFF;
        }
        // 2) bytes das pontas: cobertos so em parte, ficam como estao fora da area
        if (left_part) {
            gcw(1, 0x0F);
            gcw(0, a); gcw(8, ml); (void)base[b0]; base[b0] = 0xFF;
            if (pb & ml) { gcw(0, b); gcw(8, (uint8_t)(pb & ml)); (void)base[b0]; base[b0] = 0xFF; }
        }
        if (right_part) {
            gcw(1, 0x0F);
            gcw(0, a); gcw(8, mr); (void)base[b1]; base[b1] = 0xFF;
            if (pb & mr) { gcw(0, b); gcw(8, (uint8_t)(pb & mr)); (void)base[b1]; base[b1] = 0xFF; }
        }
    }
    gc_restore();
}
