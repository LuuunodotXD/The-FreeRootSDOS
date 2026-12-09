// vga_mode.c
// Manipulação de modos VGA por hardware (sem BIOS)
// Apenas entrada nos modos gráficos. A saída é feita via reboot, que
// restaura o modo texto original através do bootloader.

#include "vga_mode.h"
#include "io.h"
#include "rmcall.h"
#include <stdint.h>

// ----------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------

static void crtc_unlock(void) {
    outb(0x3D4, 0x11);
    outb(0x3D5, inb(0x3D5) & ~0x80);
}

static void write_regs(uint16_t port, const uint8_t *data, int count) {
    for (int i = 0; i < count; i++) {
        outb(port, (uint8_t)i);
        outb(port + 1, data[i]);
    }
}

// Segura o sequenciador em reset enquanto os clocks mudam.
static void seq_hold(void) {
    outb(0x3C4, 0x00);
    outb(0x3C5, 0x01);
}

// Solta o reset: o sequenciador volta a rodar.
static void seq_release(void) {
    outb(0x3C4, 0x00);
    outb(0x3C5, 0x03);
}

// Zera a memória de vídeo para o lixo do POST não aparecer como listras.
// Só funciona com o sequenciador rodando e o GC já programado.
static void vram_clear(uint32_t bytes) {
    outb(0x3C4, 0x02);
    outb(0x3C5, 0x0F);                       // escreve nos 4 planos de uma vez
    volatile uint32_t *v = (volatile uint32_t *)0xA0000;
    for (uint32_t i = 0; i < bytes / 4; i++)
        v[i] = 0;
}

// ----------------------------------------------------------------
// Modo gráfico 12h – 640×480, 16 cores planar
// ----------------------------------------------------------------
void vga_set_mode12h(void) {
    // Primeiro tenta pela BIOS de video: e o unico jeito de a saida HDMI/DVI
    // de placas modernas realmente acordar. Se deu certo, nao mexemos mais nos registradores.
    if (rm_int10(0x0012, 0, 0) >= 0) return;

    seq_hold();

    // Miscellaneous Output (25 MHz, sync negativo, 480 linhas)
    outb(0x3C2, 0xE3);

    // Sequencer: pulamos o índice 0 (reset); ele só volta no final
    static const uint8_t seq[] = { 0x03, 0x01, 0x0F, 0x00, 0x06 };
    for (int i = 1; i < 5; i++) {
        outb(0x3C4, (uint8_t)i);
        outb(0x3C5, seq[i]);
    }

    // CRTC
    crtc_unlock();
    static const uint8_t crtc[] = {
        0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0B, 0x3E,
        0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xEA, 0x8C, 0xDF, 0x28, 0x00, 0xE7, 0x04, 0xE3,
        0xFF
    };
    for (int i = 0; i < 25; i++) {
        outb(0x3D4, (uint8_t)i);
        outb(0x3D5, crtc[i]);
    }

    // Graphics Controller
    static const uint8_t gc[] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x0F, 0xFF
    };
    write_regs(0x3CE, gc, sizeof(gc));

    // Attribute Controller (o vídeo continua apagado até o fim)
    static const uint8_t ac[] = {
        0x00,0x01,0x02,0x03,0x04,0x05,0x14,0x07,
        0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F,
        0x01, 0x00, 0x0F, 0x00, 0x00
    };
    inb(0x3DA); // reset flip-flop
    for (int i = 0; i < 21; i++) {
        outb(0x3C0, (uint8_t)i);
        outb(0x3C0, ac[i]);
    }

    seq_release();
    vram_clear(80u * 480u);                  // 640x480 / 8 bits por byte

    // Agora sim: liga a saída de vídeo com a tela já preta
    inb(0x3DA);
    outb(0x3C0, 0x20);
}

// ----------------------------------------------------------------
// Modo gráfico 13h – 320×200, 256 cores (mantido para referência)
// ----------------------------------------------------------------
void vga_set_mode13h(void) {
    // Primeiro tenta pela BIOS de video: e o unico jeito de a saida HDMI/DVI
    // de placas modernas realmente acordar. Se deu certo, nao mexemos mais nos registradores.
    if (rm_int10(0x0013, 0, 0) >= 0) return;

    seq_hold();

    outb(0x3C2, 0x63);

    static const uint8_t seq[] = { 0x03, 0x01, 0x0F, 0x00, 0x0E };
    for (int i = 1; i < 5; i++) {
        outb(0x3C4, (uint8_t)i);
        outb(0x3C5, seq[i]);
    }

    crtc_unlock();
    static const uint8_t crtc[] = {
        0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F,
        0x00, 0x41, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x28, 0x40, 0x96, 0xB9, 0xA3,
        0xFF
    };
    for (int i = 0; i < 25; i++) {
        outb(0x3D4, (uint8_t)i);
        outb(0x3D5, crtc[i]);
    }

    static const uint8_t gc[] = { 0x00,0x00,0x00,0x00,0x00,0x40,0x05,0x0F,0xFF };
    write_regs(0x3CE, gc, sizeof(gc));

    static const uint8_t ac[] = {
        0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
        0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F,
        0x41, 0x00, 0x0F, 0x00, 0x00
    };
    inb(0x3DA);
    for (int i = 0; i < 21; i++) {
        outb(0x3C0, (uint8_t)i);
        outb(0x3C0, ac[i]);
    }

    seq_release();
    vram_clear(320u * 200u);                 // 1 byte por pixel (chain-4)

    inb(0x3DA);
    outb(0x3C0, 0x20);
}

// ----------------------------------------------------------------
// Setar modo texto para VESA
// ----------------------------------------------------------------
void vga_set_text_mode(void) {
    // Primeiro tenta pela BIOS de video: e o unico jeito de a saida HDMI/DVI
    // de placas modernas realmente acordar. Se deu certo, nao mexemos mais nos registradores.
    if (rm_int10(0x0003, 0, 0) >= 0) return;

    // Sequencer
    outb(0x3C4, 0x00); outb(0x3C5, 0x03); // reset
    outb(0x3C4, 0x01); outb(0x3C5, 0x00); // clocking mode
    outb(0x3C4, 0x02); outb(0x3C5, 0x03); // map mask (planos 0 e 1)
    outb(0x3C4, 0x03); outb(0x3C5, 0x00); // character map
    outb(0x3C4, 0x04); outb(0x3C5, 0x02); // memory mode

    // Misc Output
    outb(0x3C2, 0x67);

    // CRTC — desbloqueia registradores
    outb(0x3D4, 0x11); outb(0x3D5, inb(0x3D5) & 0x7F);

    // Valores padrão do CRTC para 80×25 texto
    static const uint8_t crtc[] = {
        0x5F,0x4F,0x50,0x82,0x55,0x81,0xBF,0x1F,
        0x00,0x4F,0x0D,0x0E,0x00,0x00,0x00,0x00,
        0x9C,0x0E,0x8F,0x28,0x1F,0x96,0xB9,0xA3,0xFF
    };
    for (int i = 0; i < 25; i++) {
        outb(0x3D4, (uint8_t)i);
        outb(0x3D5, crtc[i]);
    }

    // Graphics Controller
    outb(0x3CE, 0x00); outb(0x3CF, 0x00); // set/reset
    outb(0x3CE, 0x01); outb(0x3CF, 0x00); // enable set/reset
    outb(0x3CE, 0x02); outb(0x3CF, 0x00); // color compare
    outb(0x3CE, 0x03); outb(0x3CF, 0x00); // data rotate
    outb(0x3CE, 0x04); outb(0x3CF, 0x00); // read map
    outb(0x3CE, 0x05); outb(0x3CF, 0x10); // mode
    outb(0x3CE, 0x06); outb(0x3CF, 0x0E); // misc (texto, B800)
    outb(0x3CE, 0x07); outb(0x3CF, 0x00); // color don't care
    outb(0x3CE, 0x08); outb(0x3CF, 0xFF); // bit mask

    // Attribute Controller — modo texto
    static const uint8_t attr[] = {
        0x00,0x01,0x02,0x03,0x04,0x05,0x14,0x07,
        0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F,
        0x0C,0x00,0x0F,0x08,0x00
    };
    inb(0x3DA); // reset flip-flop
    for (int i = 0; i < 21; i++) {
        outb(0x3C0, (uint8_t)i);
        outb(0x3C0, attr[i]);
    }
    outb(0x3C0, 0x20); // habilita vídeo

    // Limpa buffer de texto
    volatile uint16_t *vga = (volatile uint16_t *)0xB8000;
    for (int i = 0; i < 80 * 25; i++)
        vga[i] = 0x0720;

    // Cursor para 0,0
    outb(0x3D4, 0x0F); outb(0x3D5, 0x00);
    outb(0x3D4, 0x0E); outb(0x3D5, 0x00);
}
