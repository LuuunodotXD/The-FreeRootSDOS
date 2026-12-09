// sb16.c — Driver Sound Blaster 16
//
// Detecção: reset do DSP (handshake 0xAA) + versão >= 4.xx
// Som:      OPL3 do próprio SB16 (portas base+0x0/0x1, banco baixo,
//           compatível OPL2) — sem conflito com AdLib em 0x388
// Beeps/SFX: via OPL3 (canal 8), como a AdLib
//
// Registro: sb16_register() deve ser chamado ANTES de adlib_register().
// O sound_init() para no primeiro init() bem-sucedido, então se o SB16
// for encontrado a AdLib nunca é inicializada — sem 2 drivers ativos.

#include "sb16.h"
#include "sound.h"
#include "adlib.h"   // motor OPL compartilhado
#include "io.h"
#include "idt.h"   // timer_sleep
#include <stdint.h>

// ----------------------------------------------------------------
// Offsets de porta (relativos à base I/O)
// ----------------------------------------------------------------
#define DSP_RESET       0x06   // W: escreve 1/0 para resetar
#define DSP_READ        0x0A   // R: lê byte do DSP
#define DSP_WRITE       0x0C   // W: escreve comando/dado ao DSP
#define DSP_READ_STAT   0x0E   // R: bit7=1 → dado disponível em DSP_READ

#define OPL_PORT_ADDR   0x388   // porta FM padrao — fixa, nao depende da base da SB
#define OPL_PORT_DATA   0x389
// (OPL3 banco alto em +0x02/+0x03, não usado aqui — OPL2 compat)

// Bases I/O candidatas (jumpers padrão / PnP mais comuns)
static const uint16_t SB_BASES[] = { 0x220, 0x240, 0x260, 0x280, 0x000 };

static uint16_t sb_base  = 0;   // 0 = não detectado
static int      sb_ready = 0;

// ----------------------------------------------------------------
// DSP helpers
// ----------------------------------------------------------------

// Aguarda DSP pronto para receber comando (~timeout generoso)
static int dsp_wait_write(void) {
    for (int t = 0; t < 65535; t++)
        if (!(inb(sb_base + DSP_WRITE) & 0x80)) return 0;
    return -1;   // timeout
}

// Aguarda dado disponível para leitura
static int dsp_wait_read(void) {
    for (int t = 0; t < 65535; t++)
        if (inb(sb_base + DSP_READ_STAT) & 0x80) return 0;
    return -1;   // timeout
}

static int dsp_write_cmd(uint8_t cmd) {
    if (dsp_wait_write() != 0) return -1;
    outb(sb_base + DSP_WRITE, cmd);
    return 0;
}

static int dsp_read_byte(uint8_t *out) {
    if (dsp_wait_read() != 0) return -1;
    *out = inb(sb_base + DSP_READ);
    return 0;
}

// Reset do DSP numa base específica — retorna 0 se responder 0xAA
static int dsp_reset(uint16_t base) {
    outb(base + DSP_RESET, 1);
    // Delay mínimo de ~3 µs via I/O reads
    for (int i = 0; i < 300; i++) inb(base + DSP_READ_STAT);
    outb(base + DSP_RESET, 0);

    // Aguarda resposta 0xAA em até ~100 ms
    for (int t = 0; t < 100000; t++) {
        if ((inb(base + DSP_READ_STAT) & 0x80) &&
            inb(base + DSP_READ) == 0xAA)
            return 0;
    }
    return -1;
}

// ----------------------------------------------------------------
// OPL3 — banco baixo (compatível OPL2, 9 canais)
// ----------------------------------------------------------------
// O som sai pelo mesmo motor da AdLib (adlib.c): mesmos timbres, mesma bateria, mesma
// conta de frequencia. Assim os dois drivers soam iguais e uma correcao so precisa
// ser feita num lugar.

// ----------------------------------------------------------------
// API pública
// ----------------------------------------------------------------

int sb16_init(void) {
    // 1. Procura a placa nas bases candidatas
    for (int i = 0; SB_BASES[i]; i++) {
        if (dsp_reset(SB_BASES[i]) == 0) {
            sb_base = SB_BASES[i];
            break;
        }
    }
    if (!sb_base) return -1;   // nenhuma SB encontrada

    // 2. Confirma versão do DSP >= 4 (SB16 = 4.xx; SBPro = 3.xx)
    if (dsp_write_cmd(0xE1) != 0) { sb_base = 0; return -1; }
    uint8_t major = 0, minor = 0;
    if (dsp_read_byte(&major) != 0 || dsp_read_byte(&minor) != 0) {
        sb_base = 0; return -1;
    }
    (void)minor;
    if (major < 4) { sb_base = 0; return -1; }   // não é SB16

    // 3. Liga o speaker do DSP (habilita saída analógica)
    dsp_write_cmd(0xD1);

    // 4. Inicializa o OPL3 no banco baixo
    adlib_enable_opl3();     // OPL3: 18 vozes em vez de 9
    adlib_hw_init();

    sb_ready = 1;
    return 0;
}

int sb16_present(void) { return sb_ready; }

void sb16_note_on(int ch, uint32_t hz, int vol, int instr) {
    if (!sb_ready) return;
    adlib_note_on(ch, hz, vol, instr);
}

void sb16_note_off(int ch) {
    if (!sb_ready) return;
    adlib_note_off(ch);
}

void sb16_beep(uint32_t hz, int vol) {
    sb16_note_on(0, hz, vol, 0 /* PIANO */);
}

void sb16_sfx_open(void) {
    if (!sb_ready) return;
    sb16_note_on(8, 784, 45, 0); timer_sleep(100); sb16_note_off(8);
}
void sb16_sfx_close(void) {
    if (!sb_ready) return;
    sb16_note_on(8, 523, 45, 0); timer_sleep(100); sb16_note_off(8);
}
void sb16_sfx_error(void) {
    if (!sb_ready) return;
    sb16_note_on(8, 220, 45, 0); timer_sleep(100); sb16_note_off(8);
}

// ----------------------------------------------------------------
// Registro no HAL de som
// ----------------------------------------------------------------
static SoundDriver sb16_drv = {
    "Sound Blaster 16",
    sb16_init,
    sb16_present,
    sb16_note_on,
    sb16_note_off,
    sb16_beep,
    sb16_sfx_open,
    sb16_sfx_close,
    sb16_sfx_error,
    1,                      // timbres extras (vem do motor da AdLib)
    18                      // vozes (OPL3)
};

// Registro incondicional — detecção real ocorre em sb16_init()
// via sound_init(). Deve ser chamado ANTES de adlib_register().
void sb16_register(void) {
    sound_register(&sb16_drv);
}
