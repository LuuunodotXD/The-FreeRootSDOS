#include "adlib.h"
#include "io.h"
#include "idt.h"   // timer_sleep
#include "sound.h"

#define OPL2_ADDR  0x388
#define OPL2_DATA  0x389

static const uint8_t OP_MOD[9] = { 0, 1, 2, 6, 7, 8, 12, 13, 14 };
static const uint8_t OP_CAR[9] = { 3, 4, 5, 9, 10, 11, 15, 16, 17 };
static uint8_t ch_b0[18];
static int     nvoices = 9;      // 9 no OPL2; 18 quando o OPL3 do SB16 esta ligado
static int adlib_ready = 1;   // flag de presença
static uint8_t opl2_read(uint8_t reg) {
    outb(OPL2_ADDR, reg);
    for (int i = 0; i < 6; i++) inb(OPL2_ADDR);
    return inb(OPL2_DATA);
}

// ----------------------------------------------------------------
// Definição da estrutura de patch (instrumento)
// ----------------------------------------------------------------
// Registradores do OPL2 (por operador):
//   0x20: AM(80) VIB(40) SUSTENTA(20) KSR(10) multiplicador(0-F)
//   0x40: KSL(C0) volume (0 = mais alto, 3F = mudo, passos de 0,75 dB)
//   0x60: ataque<<4 | decaimento      0x80: nivel de sustain<<4 | release
//   0xC0: realimentacao<<1 | conexao (0 = FM, 1 = aditivo)
typedef struct {
    uint8_t m_mult, m_level, m_adsr1, m_adsr2, m_wave;
    uint8_t c_mult, c_ksl,   c_adsr1, c_adsr2, c_wave;   // c_ksl: so os 2 bits de cima do 0x40
    uint8_t feedback;
} AdlibPatch;

// ----------------------------------------------------------------
// Tabela de instrumentos
// ----------------------------------------------------------------
// O chiado de antes vinha de realimentacao no maximo (0x0E) com o modulador a toda
// forca (nivel 0): isso vira ruido. Aqui o modulador fica mais baixo e a realimentacao
// so e alta nos timbres que querem ruido de proposito (caixa e pratos).
// Os timbres antigos tinham KSL (atenuacao por oitava) ligado: as notas agudas saiam fracas,
// quase mudas. Agora o KSL fica desligado e o piano tem decaimento mais lento, pra nota
// segurada nao sumir no meio.
// Instrumentos que seguram a nota (flauta, orgao, cordas, metais) usam o bit de
// sustain (0x20); os "percussivos" (piano, violao, sino) decaem sozinhos.
static const AdlibPatch patches[ADLIB_INSTR_COUNT] = {
    // PIANO
    { 0x01, 0x20, 0xF5, 0x55, 0x00,   0x01, 0x00, 0xF3, 0x44, 0x00,   0x04 },
    // FLUTE
    { 0x21, 0x3A, 0x80, 0x04, 0x00,   0x21, 0x00, 0x80, 0x04, 0x00,   0x00 },
    // BELL
    { 0x03, 0x1C, 0xF4, 0x44, 0x00,   0x01, 0x00, 0xF4, 0x44, 0x00,   0x00 },
    // BASS
    { 0x01, 0x22, 0xF3, 0x65, 0x00,   0x01, 0x00, 0xF3, 0x65, 0x00,   0x04 },
    // CLICK
    { 0x01, 0x18, 0xFA, 0x88, 0x00,   0x01, 0x00, 0xFA, 0x88, 0x00,   0x06 },
    // ORGAN
    { 0x22, 0x2A, 0xF0, 0x05, 0x00,   0x21, 0x00, 0xF0, 0x05, 0x00,   0x02 },
    // STRINGS (com vibrato)
    { 0x61, 0x2C, 0x60, 0x05, 0x00,   0x61, 0x00, 0x60, 0x05, 0x00,   0x02 },
    // BRASS
    { 0x21, 0x1A, 0xA0, 0x04, 0x00,   0x21, 0x00, 0x90, 0x04, 0x00,   0x08 },
    // GUITAR
    { 0x01, 0x22, 0xF4, 0x55, 0x00,   0x01, 0x00, 0xF2, 0x65, 0x00,   0x06 },
    // DRUM_BD: batida grave e curta
    { 0x01, 0x0C, 0xF8, 0x66, 0x00,   0x01, 0x00, 0xF7, 0x77, 0x00,   0x0A },
    // DRUM_SD: caixa = ruido (modulador agudo + realimentacao alta)
    { 0x0F, 0x00, 0xF8, 0x88, 0x00,   0x01, 0x00, 0xF8, 0x88, 0x00,   0x0E },
    // DRUM_HH: chimbal, ruido bem curto
    { 0x0F, 0x00, 0xFA, 0xAA, 0x00,   0x0F, 0x00, 0xFA, 0xAA, 0x00,   0x0E },
    // DRUM_CY: prato, ruido com cauda mais longa
    { 0x0F, 0x00, 0xF6, 0x55, 0x00,   0x0F, 0x00, 0xF6, 0x55, 0x00,   0x0E },
    // DRUM_TOM: tom afinado
    { 0x01, 0x18, 0xF6, 0x66, 0x00,   0x01, 0x00, 0xF6, 0x77, 0x00,   0x04 },
};

// Timbre que ja esta carregado em cada canal (evita reescrever o patch inteiro a cada nota)
static int8_t ch_instr[18] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };

// ----------------------------------------------------------------
// Escrita com timing
// ----------------------------------------------------------------
// reg >= 0x100 = segundo banco do OPL3 (portas 0x38A/0x38B)
static void opl2_write(uint16_t reg, uint8_t val) {
    uint16_t pa = (reg & 0x100) ? 0x38A : OPL2_ADDR;
    uint16_t pd = (reg & 0x100) ? 0x38B : OPL2_DATA;
    outb(pa, (uint8_t)reg);
    for (int i = 0; i < 6; i++) inb(pa);
    outb(pd, val);
    for (int i = 0; i < 35; i++) inb(pa);
}

// Escreve no registrador 'base' do canal ch (0-17): os canais 9-17 ficam no banco 2
// e usam os mesmos deslocamentos de operador dos canais 0-8.
static void chw(int ch, int reg, uint8_t val) {
    opl2_write((uint16_t)((ch >= 9 ? 0x100 : 0) | reg), val);
}

static void apply_patch(int ch, const AdlibPatch *p) {
    int ci = ch % 9;
    uint8_t m = OP_MOD[ci];
    uint8_t c = OP_CAR[ci];

    chw(ch, 0x20 + m, p->m_mult);
    chw(ch, 0x40 + m, p->m_level);
    chw(ch, 0x60 + m, p->m_adsr1);
    chw(ch, 0x80 + m, p->m_adsr2);
    chw(ch, 0xE0 + m, p->m_wave);

    chw(ch, 0x20 + c, p->c_mult);
    chw(ch, 0x60 + c, p->c_adsr1);
    chw(ch, 0x80 + c, p->c_adsr2);
    chw(ch, 0xE0 + c, p->c_wave);

    chw(ch, 0xC0 + ci, p->feedback | 0x30);   // 0x30: saida nos dois lados (OPL3); o OPL2 ignora
}

static void hz_to_fnum(uint32_t hz, int *block, uint32_t *fnum) {
    *block = 0;
    uint32_t fn = (hz << 20) / 49716;
    while (fn > 1023 && *block < 7) {
        fn >>= 1;
        (*block)++;
    }
    if (fn > 1023) fn = 1023;
    *fnum = fn;
}

// ----------------------------------------------------------------
// Inicialização e detecção de presença
// ----------------------------------------------------------------
// Poe o chip em estado conhecido (sem detectar). O driver do SB16 usa esta mesma funcao:
// o OPL3 da placa responde nas mesmas portas e fala o mesmo dialeto do OPL2.
// Liga o modo OPL3 (so o SB16 chama): o chip passa a ter 18 canais (2 bancos de 9).
// Deve vir ANTES de adlib_hw_init(), que limpa todos os canais.
void adlib_enable_opl3(void) {
    opl2_write(0x105, 0x01);       // bit NEW = 1: libera o segundo banco
    opl2_write(0x104, 0x00);       // sem canais de 4 operadores
    nvoices = 18;
}

int adlib_voice_count(void) { return nvoices; }

void adlib_hw_init(void) {
    opl2_write(0x01, 0x20);   // habilita waveform select
    opl2_write(0xBD, 0x00);   // percussão desligada
    for (int i = 0; i < nvoices; i++) {
        ch_b0[i] = 0;
        ch_instr[i] = -1;
        chw(i, 0xB0 + i % 9, 0x00);
        chw(i, 0x40 + OP_MOD[i % 9], 0x3F);
        chw(i, 0x40 + OP_CAR[i % 9], 0x3F);
    }
    adlib_ready = 1;
}

int adlib_init(void) {
    // ---- Detecção do OPL2 (sequência padrão) ----
    // 1. Reset dos timers
    opl2_write(0x04, 0x60);   // para timer 1 e 2
    opl2_write(0x04, 0x80);   // limpa flag de IRQ

    // 2. Lê status — bits 7,6,5 devem ser 0
    uint8_t status1 = inb(OPL2_ADDR);
    if (status1 & 0xE0) { adlib_ready = 0; return -1; }

    // 3. Liga timer 1
    opl2_write(0x02, 0xFF);   // timer 1 = 255
    opl2_write(0x04, 0x21);   // start timer 1

    // 4. Aguarda (~80μs via reads)
    for (int i = 0; i < 200; i++) inb(OPL2_ADDR);

    // 5. Lê status — bit 7 e bit 6 devem estar setados
    uint8_t status2 = inb(OPL2_ADDR);
    if ((status2 & 0xE0) != 0xC0) { adlib_ready = 0; return -1; }

    // 6. Reset final
    opl2_write(0x04, 0x60);
    opl2_write(0x04, 0x80);

    adlib_hw_init();
    return 0;
}

int adlib_present(void) {
    return adlib_ready;
}

// ----------------------------------------------------------------
// API de som
// ----------------------------------------------------------------
void adlib_note_on(int ch, uint32_t hz, int vol, int instr) {
    if (!adlib_ready) return;
    if (ch < 0 || ch >= nvoices) return;
    AdlibInstr i = (AdlibInstr)instr;
    if ((unsigned)i >= ADLIB_INSTR_COUNT) i = ADLIB_PIANO;
    if (vol < 0) vol = 0;
    if (vol > 63) vol = 63;

    // key-off antes de mexer no canal (a nota anterior entra na fase de release)
    chw(ch, 0xB0 + ch % 9, ch_b0[ch] & (uint8_t)~0x20);

    // Troca de patch so quando o timbre mudou: menos escrita e menos "estalo"
    if (ch_instr[ch] != (int8_t)i) {
        apply_patch(ch, &patches[i]);
        ch_instr[ch] = (int8_t)i;
    }
    // Volume no portador (junto com o KSL do timbre)
    chw(ch, 0x40 + OP_CAR[ch % 9], (uint8_t)(patches[i].c_ksl | (63 - vol)));

    int block; uint32_t fnum;
    hz_to_fnum(hz, &block, &fnum);

    chw(ch, 0xA0 + ch % 9, fnum & 0xFF);
    uint8_t b0 = (uint8_t)(0x20 | ((block & 0x07) << 2) | ((fnum >> 8) & 0x03));
    ch_b0[ch] = b0;
    chw(ch, 0xB0 + ch % 9, b0);
}

void adlib_note_off(int ch) {
    if (!adlib_ready) return;
    if (ch < 0 || ch >= nvoices) return;
    chw(ch, 0xB0 + ch % 9, ch_b0[ch] & (uint8_t)~0x20);
}

void adlib_beep(uint32_t hz, int vol) {
    adlib_note_on(0, hz, vol, ADLIB_PIANO);
}

void adlib_sfx_open(void) {
    if (!adlib_ready) return;
    adlib_note_on(8, 784, 45, ADLIB_PIANO);
    timer_sleep(100);
    adlib_note_off(8);
}

void adlib_sfx_close(void) {
    if (!adlib_ready) return;
    adlib_note_on(8, 523, 45, ADLIB_PIANO);
    timer_sleep(100);
    adlib_note_off(8);
}

void adlib_sfx_error(void) {
    if (!adlib_ready) return;
    adlib_note_on(8, 220, 45, ADLIB_PIANO);
    timer_sleep(100);
    adlib_note_off(8);
}

// ----------------------------------------------------------------
// Registro no HAL
// ----------------------------------------------------------------
static SoundDriver adlib_drv = {
    "AdLib OPL2",
    adlib_init,
    adlib_present,
    adlib_note_on,
    adlib_note_off,
    adlib_beep,
    adlib_sfx_open,
    adlib_sfx_close,
    adlib_sfx_error,
    1                       // entende os timbres extras (orgao, cordas, bateria...)
};

void adlib_register(void) {
    if (adlib_present())
        sound_register(&adlib_drv);
}
