#include "bmp.h"
#include "vfs.h"
#include "vga_mode.h"
#include "io.h"
#include "keyboard.h"
#include "terminal.h"
#include "balloon.h"
#include <stdint.h>

// Layout da tela em modo 13h (320x200)
#define SCR_W      320
#define SCR_H      200
#define BAR_H      9                  // altura da barra de status
#define VIEW_H     (SCR_H - BAR_H)    // área útil para a imagem

// Cores reservadas pra barra de status (ficam no fim da paleta)
#define COL_BLACK  254
#define COL_WHITE  255

// ---- Leitura little-endian sem se preocupar com alinhamento ----
static uint16_t r16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t r32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int32_t r32s(const uint8_t *p) {
    return (int32_t)r32(p);
}

// ---- Paletas ----

// Cubo de cores 6x6x6 (216 cores) pra imagens true color
static void set_cube_palette(void) {
    for (int r = 0; r < 6; r++)
    for (int g = 0; g < 6; g++)
    for (int b = 0; b < 6; b++) {
        outb(0x3C8, (uint8_t)(r * 36 + g * 6 + b));
        outb(0x3C9, (uint8_t)(r * 63 / 5));
        outb(0x3C9, (uint8_t)(g * 63 / 5));
        outb(0x3C9, (uint8_t)(b * 63 / 5));
    }
}

// Copia a paleta do próprio BMP (que vem em BGRA, 4 bytes por cor)
static void set_bmp_palette(const uint8_t *pal, int n) {
    for (int i = 0; i < n && i < 256; i++) {
        outb(0x3C8, (uint8_t)i);
        outb(0x3C9, pal[i*4 + 2] >> 2);  // R
        outb(0x3C9, pal[i*4 + 1] >> 2);  // G
        outb(0x3C9, pal[i*4 + 0] >> 2);  // B
    }
}

// Preto e branco da barra de status. Sempre por último, pra não
// ser sobrescrito pela paleta da imagem.
static void set_status_colors(void) {
    outb(0x3C8, COL_BLACK);
    outb(0x3C9, 0);  outb(0x3C9, 0);  outb(0x3C9, 0);
    outb(0x3C8, COL_WHITE);
    outb(0x3C9, 63); outb(0x3C9, 63); outb(0x3C9, 63);
}

// Converte RGB 8 bits pro índice do cubo (com arredondamento!)
static uint8_t map_rgb(uint8_t r, uint8_t g, uint8_t b) {
    return (uint8_t)(((r * 5 + 127) / 255) * 36 +
                     ((g * 5 + 127) / 255) * 6 +
                     ((b * 5 + 127) / 255));
}

// Fonte 5x7 so com as letras que a mensagem da barra usa (cada byte e uma linha, 5 bits uteis)
static const char glyph_chars[] = "ACEILNOPQRSTU";
static const uint8_t glyph_rows[13][7] = {
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, // A
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, // C
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, // E
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, // I
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, // L
    {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, // N
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, // O
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, // P
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, // Q
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, // R
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, // S
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, // T
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, // U
};
static const uint8_t *glyph(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');   // minuscula vira maiuscula
    for (int i = 0; glyph_chars[i]; i++)
        if (glyph_chars[i] == c) return glyph_rows[i];
    return 0;                                              // espaco ou letra que a fonte nao tem
}

// Escreve texto em modo 13h usando a mini fonte acima
static void m13_puts(volatile uint8_t *vram, int x, int y, const char *s) {
    for (; *s; s++, x += 6) {
        const uint8_t *g = glyph(*s);
        if (!g) continue;
        for (int row = 0; row < 7; row++)
            for (int col = 0; col < 5; col++)
                if (g[row] & (0x10 >> col))
                    vram[(y + row) * SCR_W + x + col] = COL_WHITE;
    }
}

// ---- Espera uma tecla ----
static void wait_input(void) {
    // Descarta teclas antigas (tipo o Enter que rodou o comando),
    // senão a imagem fecha antes de dar tempo de ver.
    while (getchar_nonblock() > 0) { }

    while (getchar_nonblock() <= 0) {
        // sti garante que o hlt acorda com a próxima interrupção
        asm volatile ("sti; hlt");
    }
}

// ---- Pega o pixel (x, y) já convertido pra índice de cor ----
static uint8_t get_pixel(const uint8_t *row, int x, int bpp) {
    switch (bpp) {
        case 32: { const uint8_t *p = row + x * 4; return map_rgb(p[2], p[1], p[0]); }
        case 24: { const uint8_t *p = row + x * 3; return map_rgb(p[2], p[1], p[0]); }
        case 8:  return row[x];
        case 4:  { uint8_t b = row[x >> 1]; return (x & 1) ? (b & 0x0F) : (b >> 4); }
        default: return (row[x >> 3] >> (7 - (x & 7))) & 1;   // 1bpp
    }
}

static int bmp_show(const uint8_t *data, uint32_t size);

int bmp_view(const char *path) {
    const uint8_t *data; uint32_t size; void *rel;
    if (vfs_load(path, &data, &size, &rel) < 0) return BMP_ERR_NOFILE;
    int rc = bmp_show(data, size);
    vfs_release(rel);
    return rc;
}

static int bmp_show(const uint8_t *data, uint32_t size) {
    if (size < 54) return BMP_ERR_NOT_BMP;

    // Todo BMP começa com "BM"
    if (data[0] != 'B' || data[1] != 'M') return BMP_ERR_NOT_BMP;

    uint32_t data_off = r32 (data + 10);
    uint32_t dib_size = r32 (data + 14);
    int32_t  width    = r32s(data + 18);
    int32_t  height   = r32s(data + 22);
    uint16_t bpp      = r16 (data + 28);
    uint32_t compr    = r32 (data + 30);
    uint32_t clr_used = r32 (data + 46);
    int      flip     = (height > 0);      // positivo = linhas de baixo pra cima
    if (height < 0) height = -height;

    if (dib_size < 40)                     return BMP_ERR_UNSUPPORTED; // formato OS/2 antigo
    if (width < 1  || width  > 16384)      return BMP_ERR_BAD_SIZE;
    if (height < 1 || height > 16384)      return BMP_ERR_BAD_SIZE;
    // 32bpp costuma vir como BI_BITFIELDS (3); tratamos como BGRA normal
    if (compr != 0 && !(compr == 3 && bpp == 32)) return BMP_ERR_UNSUPPORTED;
    if (bpp != 32 && bpp != 24 && bpp != 8 && bpp != 4 && bpp != 1)
        return BMP_ERR_UNSUPPORTED;

    uint32_t row_stride = (((uint32_t)width * bpp + 31) / 32) * 4;

    // Imagens que cabem em 320x200 usam a tela toda (1:1, sem perder linhas).
    // As maiores continuam reservando espaço pra barra de status.
    int small  = (width <= SCR_W && height <= SCR_H);
    int area_h = small ? SCR_H : VIEW_H;

    // Calcula o tamanho final mantendo a proporção da imagem
    int dst_w, dst_h;
    if ((int32_t)width * area_h > (int32_t)height * SCR_W) {
        dst_w = SCR_W;
        dst_h = (int)((int32_t)height * SCR_W / width);
    } else {
        dst_h = area_h;
        dst_w = (int)((int32_t)width * area_h / height);
    }
    if (dst_w < 1) dst_w = 1;
    if (dst_h < 1) dst_h = 1;
    int x0 = (SCR_W  - dst_w) / 2;
    int y0 = (area_h - dst_h) / 2;

    // Quem chamou estava no Balloon (modo gráfico) ou no shell de texto? Bit 0 do registrador
    // "miscelanea" do controlador gráfico VGA: 1 = modo gráfico. Serve pra voltar pro lugar certo.
    outb(0x3CE, 6);
    int was_gfx = inb(0x3CF) & 1;

    // Agora sim, entra no modo gráfico
    vga_set_mode13h();
    volatile uint8_t *vram = (volatile uint8_t *)0xA0000;

    // Paleta primeiro, depois as cores da barra por cima
    if (bpp >= 24) {
        set_cube_palette();
    } else {
        uint32_t max_colors = 1u << bpp;
        uint32_t n = clr_used ? clr_used : max_colors;
        if (n > max_colors) n = max_colors;
        set_bmp_palette(data + 14 + dib_size, (int)n);
    }
    set_status_colors();

    // Fundo preto
    for (int i = 0; i < SCR_W * SCR_H; i++) vram[i] = COL_BLACK;

    // Desenha a imagem (reduzindo/ampliando por vizinho mais próximo)
    for (int dy = 0; dy < dst_h; dy++) {
        int src_y = (int)((int32_t)dy * height / dst_h);
        if (flip) src_y = height - 1 - src_y;
        const uint8_t *row = data + data_off + (uint32_t)src_y * row_stride;

        for (int dx = 0; dx < dst_w; dx++) {
            int src_x = (int)((int32_t)dx * width / dst_w);
            vram[(y0 + dy) * SCR_W + x0 + dx] = get_pixel(row, src_x, bpp);
        }
    }

    // Barra de status (só pras imagens que deixaram espaço pra ela)
    if (!small) {
        for (int y = VIEW_H; y < SCR_H; y++)
            for (int x = 0; x < SCR_W; x++)
                vram[y * SCR_W + x] = COL_BLACK;
        m13_puts(vram, 4, VIEW_H + 1, "PRESSIONE QUALQUER TECLA PARA SAIR");
    }

    wait_input();

    // Volta pra onde estava: Balloon (repinta tudo, inclusive se veio do terminal dele) ou shell
    if (was_gfx) { vga_set_mode12h(); balloon_redraw(); }
    else         { vga_set_text_mode(); terminal_clear(); }
    return BMP_OK;
}