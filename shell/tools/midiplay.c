// midiplay.c — Reprodutor de Standard MIDI File (.mid)
//
// Lê o arquivo binário, faz o parsing dos chunks MThd/MTrk e reproduz
// os eventos em tempo real usando o HAL de som (sound_note_on/off).
// Suporta formato 0 (single track) e formato 1 (multi-track, até 8
// tracks mesclados por tempo absoluto).
//
// Como o OPL só tem 9 canais físicos e 5 timbres (sound.h), instrumentos
// GM (0-127) são mapeados por faixa para o timbre mais parecido, e vozes
// MIDI simultâneas são alocadas nos 9 canais físicos com roubo de voz
// (voice stealing) round-robin quando não há canal livre.
//
// Limitações conhecidas: sem suporte a SMPTE timecode (usa PPQN) e sem
// pitch bend. A bateria (canal 10) usa timbres de ruido proprios (bumbo,
// caixa, chimbal, prato, tom) quando o driver de som suporta timbres extras.

#include "midiplay.h"
#include "fs.h"
#include "fs_disk.h"
#include "vfs.h"
#include "sound.h"
#include "terminal.h"
#include "idt.h"
#include "keyboard.h"
#include <stdint.h>

// ----------------------------------------------------------------
// Limites
// ----------------------------------------------------------------
#define MIDI_MAX_TRACKS   8
#define MIDI_MAX_VOICES   18   // maximo de canais fisicos (OPL3 do SB16)
static int nvoices = 9;        // canais fisicos do driver ativo (9 no OPL2)

// ----------------------------------------------------------------
// Leitura de arquivo (binário, tamanho explícito)
// ----------------------------------------------------------------
// ----------------------------------------------------------------
// Leitura big-endian
// ----------------------------------------------------------------
static uint32_t rd_u32(const uint8_t *p) {
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|(uint32_t)p[3];
}
static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0]<<8)|p[1]);
}

// Variable-length quantity (delta-time e tamanhos de meta/sysex)
static uint32_t rd_vlq(const uint8_t **p, const uint8_t *end) {
    uint32_t v = 0;
    while (*p < end) {
        uint8_t b = **p; (*p)++;
        v = (v << 7) | (uint32_t)(b & 0x7F);
        if (!(b & 0x80)) break;
    }
    return v;
}

// ----------------------------------------------------------------
// Mapeamento GM (0-127) -> timbre
// ----------------------------------------------------------------
// Versao simples, so com os 5 timbres que todo driver tem
static int gm_to_instr_basic(uint8_t program) {
    if (program < 16) return SOUND_PIANO;   // Piano / Chromatic Perc.
    if (program < 32) return SOUND_PIANO;   // Organ / Guitar
    if (program < 40) return SOUND_BASS;    // Bass
    if (program < 56) return SOUND_FLUTE;   // Strings / Ensemble
    if (program < 72) return SOUND_BELL;    // Brass / Reed (timbre brilhante)
    if (program < 96) return SOUND_FLUTE;   // Pipe / Synth Lead / Pad
    return SOUND_CLICK;                     // Synth FX / Percussivo
}

// Versao completa, para drivers com timbres extras (AdLib)
static int gm_to_instr_ext(uint8_t program) {
    int fam = program >> 3;                 // 16 familias de 8 programas
    switch (fam) {
        case 0:  return SOUND_PIANO;        // pianos
        case 1:  return SOUND_BELL;         // percussao cromatica (celesta, vibrafone...)
        case 2:  return SOUND_ORGAN;        // orgaos
        case 3:  return SOUND_GUITAR;       // violoes
        case 4:  return SOUND_BASS;         // baixos
        case 5:  return SOUND_STRINGS;      // cordas
        case 6:  return SOUND_STRINGS;      // conjuntos
        case 7:  return SOUND_BRASS;        // metais
        case 8:  return SOUND_FLUTE;        // palhetas
        case 9:  return SOUND_FLUTE;        // flautas
        case 10: return SOUND_BRASS;        // synth lead
        case 11: return SOUND_STRINGS;      // synth pad
        case 12: return SOUND_BELL;         // synth fx
        case 13: return SOUND_GUITAR;       // etnicos
        case 14: return SOUND_BELL;         // percussivos
        default: return SOUND_CLICK;        // efeitos sonoros
    }
}

static int g_ext = 0;   // o driver ativo entende os timbres extras?

static int gm_to_instr(uint8_t program) {
    return g_ext ? gm_to_instr_ext(program) : gm_to_instr_basic(program);
}

// ----------------------------------------------------------------
// Nota MIDI (0-127) -> frequência em Hz
// Tabela pré-computada (evita ponto flutuante em kernel freestanding)
// A4 = nota 69 = 440 Hz; cada semitom = *2^(1/12)
// ----------------------------------------------------------------
static const uint16_t note_hz[128] = {
    8,9,9,10,10,11,12,12,13,14,15,15,
    16,17,18,19,21,22,23,25,26,28,29,31,
    33,35,37,39,41,44,46,49,52,55,58,62,
    65,69,73,78,82,87,92,98,104,110,117,123,
    131,139,147,156,165,175,185,196,208,220,233,247,
    262,277,294,311,330,349,370,392,415,440,466,494,
    523,554,587,622,659,698,740,784,831,880,932,988,
    1047,1109,1175,1245,1319,1397,1480,1568,1661,1760,1865,1976,
    2093,2217,2349,2489,2637,2794,2960,3136,3322,3520,3729,3951,
    4186,4435,4699,4978,5274,5588,5920,6272,6645,7040,7459,7902
};

// ----------------------------------------------------------------
// Bateria (canal 10): nota GM -> timbre + frequencia de base
// Os timbres de ruido (caixa, chimbal, prato) tem o modulador em multiplo alto,
// entao a frequencia de base e baixa de proposito.
// ----------------------------------------------------------------
static void drum_voice(int note, int *instr, uint32_t *hz) {
    if (!g_ext) { *instr = SOUND_CLICK; *hz = (note < 128) ? note_hz[note] : 440; return; }
    switch (note) {
        case 35: case 36:                       *instr = SOUND_DRUM_BD;  *hz = 55;  break;
        case 37: case 38: case 39: case 40:     *instr = SOUND_DRUM_SD;  *hz = 200; break;
        case 41: case 43: case 45: case 47:
        case 48: case 50:                       *instr = SOUND_DRUM_TOM; *hz = note_hz[note] * 2u; break;
        case 42: case 44: case 46:              *instr = SOUND_DRUM_HH;  *hz = 300; break;
        case 49: case 51: case 52: case 53:
        case 55: case 57: case 59:              *instr = SOUND_DRUM_CY;  *hz = 420; break;
        default:                                *instr = SOUND_CLICK;    *hz = 800; break;
    }
}

// ----------------------------------------------------------------
// Volume: velocity e volume do canal -> 0..63 do driver (volume 100 = nominal, o padrao GM)
// O OPL atenua em dB (0,75 dB por passo), entao a conta e logaritmica: cada vez que a
// amplitude cai pela metade sao 8 passos. Sobra uma folga (HEADROOM) pra 9 vozes juntas
// nao estourarem e distorcerem.
// ----------------------------------------------------------------
#define HEADROOM 3
static int amp_to_vol(int amp) {              // amp 0..127
    if (amp <= 0) return 0;
    if (amp > 127) amp = 127;                     // arquivo corrompido nao pode estourar a tabela
    static const uint8_t frac[8] = { 8, 6, 5, 4, 3, 2, 1, 1 };   // 8*log2(127/r) pra r = 64..127
    int h = 0, r = amp;
    while (r < 64) { r <<= 1; h++; }
    int steps = h * 8 + frac[(r - 64) >> 3];
    int vol = 63 - HEADROOM - steps;
    return vol < 0 ? 0 : vol;
}

// ----------------------------------------------------------------
// Estado dos canais MIDI (0-15)
// ----------------------------------------------------------------
static uint8_t chan_program[16];   // timbre (Program Change)
static uint8_t chan_vol[16];       // CC7 volume
static uint8_t chan_expr[16];      // CC11 expressao
static uint8_t chan_pedal[16];     // CC64 pedal de sustain (1 = apertado)

// ----------------------------------------------------------------
// Estado das vozes físicas (canais OPL 0-8)
// ----------------------------------------------------------------
typedef struct {
    int      active;     // soando (tecla segurada ou segurada pelo pedal)
    int      sust;       // tecla ja solta, mas o pedal segura
    int      midi_ch;
    int      note;
    uint32_t stamp;      // ultimo uso (pra reaproveitar a voz mais "velha")
    uint32_t start_ms;   // quando a nota comecou (tempo da musica)
    int      vol;        // volume com que entrou (0..63)
    int      decay_ms;   // ms por passo de queda de volume (0 = timbre que sustenta, nao cai)
} Voice;

static Voice    voices[MIDI_MAX_VOICES];
static uint32_t clk_ms;          // tempo da musica em ms (definido de fato mais abaixo)
static uint32_t voice_clock;

static void voice_release(int v) {
    sound_note_off(v);
    voices[v].active = 0;
    voices[v].sust   = 0;
    voices[v].stamp  = ++voice_clock;
}

// Escolhe a voz: primeiro uma livre (a que esta quieta ha mais tempo, pro release das outras
// nao ser cortado), depois uma que so o pedal segura, por fim a mais antiga em uso.
// Quanto o timbre cai sozinho: ms para perder um passo (0,75 dB) de volume. Piano, violao e
// sino morrem devagar mesmo com a tecla apertada; bateria some rapido; os demais sustentam.
static int instr_decay_ms(int instr) {
    switch (instr) {
        case SOUND_PIANO: case SOUND_GUITAR: return 90;
        case SOUND_BELL:                     return 120;
        case SOUND_DRUM_BD: case SOUND_DRUM_SD: case SOUND_DRUM_HH:
        case SOUND_DRUM_CY: case SOUND_DRUM_TOM: case SOUND_CLICK: return 20;
        default:                             return 0;
    }
}

// Estimativa de quanto ainda se ouve dessa voz (em passos de volume). A voz mais baixa e
// a melhor candidata a ser cortada: nota de piano de 4 s atras ja e quase inaudivel, e e
// melhor roubar ela do que a que acabou de entrar.
static int voice_level(int i) {
    int lv = voices[i].vol;
    if (voices[i].decay_ms) lv -= (int)((clk_ms - voices[i].start_ms) / (uint32_t)voices[i].decay_ms);
    if (voices[i].sust) lv -= 4;                      // so o pedal segura: um pouco mais barata
    return lv;
}

static int voice_alloc(int midi_ch, int note, int instr, int vol) {
    int best = -1;
    for (int i = 0; i < nvoices; i++)                 // 1) voz livre (a quieta ha mais tempo)
        if (!voices[i].active && (best < 0 || voices[i].stamp < voices[best].stamp)) best = i;
    if (best < 0) {                                   // 2) a que menos se ouve
        best = 0;
        for (int i = 1; i < nvoices; i++)
            if (voice_level(i) < voice_level(best)) best = i;
        sound_note_off(best);
    }
    voices[best].active = 1; voices[best].sust = 0;
    voices[best].midi_ch = midi_ch; voices[best].note = note;
    voices[best].stamp = ++voice_clock;
    voices[best].start_ms = clk_ms; voices[best].vol = vol; voices[best].decay_ms = instr_decay_ms(instr);
    return best;
}

static int voice_find(int midi_ch, int note) {
    for (int i = 0; i < nvoices; i++)
        if (voices[i].active && !voices[i].sust && voices[i].midi_ch==midi_ch && voices[i].note==note) return i;
    return -1;
}

static void voice_note_off(int midi_ch, int note) {
    int v = voice_find(midi_ch, note);
    if (v < 0) return;
    if (chan_pedal[midi_ch]) voices[v].sust = 1;     // pedal apertado: segura ate soltar
    else                     voice_release(v);
}

static void voice_pedal_up(int midi_ch) {
    for (int i = 0; i < nvoices; i++)
        if (voices[i].active && voices[i].sust && voices[i].midi_ch == midi_ch) voice_release(i);
}

static void voice_free_all(void) {
    for (int i = 0; i < nvoices; i++) {
        if (voices[i].active) sound_note_off(i);
        voices[i].active = 0; voices[i].sust = 0; voices[i].stamp = 0;
    }
    voice_clock = 0;
}

// ----------------------------------------------------------------
// Cursor de track
// ----------------------------------------------------------------
typedef struct {
    const uint8_t *ptr;
    const uint8_t *end;
    uint32_t        next_tick;   // tick absoluto do proximo evento
    uint8_t         running_status;
    int             active;
} Track;

static Track tracks[MIDI_MAX_TRACKS];
static int   ntracks;

// Tempo global em microssegundos por quarter-note — default 500000 (120 BPM),
// padrão MIDI se nenhum evento Set Tempo aparecer antes.
static uint32_t g_tempo_us = 500000;

// ----------------------------------------------------------------
// Relogio da musica
// ----------------------------------------------------------------
// Antes cada pausa era truncada pra ms inteiros e o erro se acumulava (a musica saia
// rapida/arrastada e "engasgava"). Agora o tempo da musica e somado com precisao de
// microssegundos e a espera e sempre ate um instante absoluto: se um evento atrasar,
// o seguinte espera menos e a musica se recupera sozinha.
static uint32_t clk_start_ms;    // timer_get_ticks() no inicio
static uint32_t clk_us_frac;     // sobra de microssegundos (0..999)

static void clk_advance(uint32_t delta_ticks, uint16_t division) {
    uint32_t whole = delta_ticks / division;          // quartos inteiros
    uint32_t rem   = delta_ticks % division;
    uint32_t us    = 0;
    clk_ms += whole * (g_tempo_us / 1000u);
    clk_us_frac += whole * (g_tempo_us % 1000u);
    if (rem) {
        // rem < division <= 32767; evita estouro de 32 bits em tempos muito lentos
        if (g_tempo_us <= 0xFFFFFFFFu / rem) us = (rem * g_tempo_us) / division;
        else                                  us = (rem * (g_tempo_us / 64u)) / division * 64u;
    }
    clk_ms += us / 1000u;
    clk_us_frac += us % 1000u;
    clk_ms += clk_us_frac / 1000u;
    clk_us_frac %= 1000u;
}

// Espera ate o instante atual da musica. Retorna 1 se o usuario apertou ESC.
static int clk_wait(void) {
    uint32_t target = clk_start_ms + clk_ms;
    while ((int32_t)(timer_get_ticks() - target) < 0) {
        while (keyboard_available()) {
            if (getchar_nonblock() == KEY_ESC) return 1;
        }
        asm volatile ("hlt");
    }
    while (keyboard_available()) {                    // mesmo sem espera, ESC precisa funcionar
        if (getchar_nonblock() == KEY_ESC) return 1;
    }
    return 0;
}

// ----------------------------------------------------------------
// Processa um evento de uma track. Retorna 1 se foi Fim de Track.
// ----------------------------------------------------------------
static int process_event(Track *tr, int track_idx) {
    (void)track_idx;
    if (tr->ptr >= tr->end) return 1;

    uint8_t status = *tr->ptr;
    if (status & 0x80) { tr->ptr++; tr->running_status = status; }
    else                 status = tr->running_status;   // running status

    uint8_t hi = (uint8_t)(status & 0xF0);
    uint8_t ch = (uint8_t)(status & 0x0F);

    if (status == 0xFF) {
        // Meta evento
        if (tr->ptr >= tr->end) return 1;
        uint8_t type = *tr->ptr++;
        uint32_t len = rd_vlq(&tr->ptr, tr->end);
        const uint8_t *data = tr->ptr;
        if (len > (uint32_t)(tr->end - tr->ptr)) { tr->ptr = tr->end; return 1; }
        tr->ptr += len;

        if (type == 0x51 && len >= 3) {   // Set Tempo
            uint32_t us = ((uint32_t)data[0]<<16)|((uint32_t)data[1]<<8)|data[2];
            g_tempo_us = us ? us : 1;
        } else if (type == 0x2F) {         // End of Track
            return 1;
        }
        return 0;
    }

    if (status == 0xF0 || status == 0xF7) {   // SysEx — pula
        uint32_t len = rd_vlq(&tr->ptr, tr->end);
        if (len > (uint32_t)(tr->end - tr->ptr)) { tr->ptr = tr->end; return 1; }
        tr->ptr += len;
        return 0;
    }

    // Quantos bytes de dados esse evento tem (e confere se cabem na track)
    int need = (hi == 0xC0 || hi == 0xD0) ? 1 : 2;
    if (tr->end - tr->ptr < need) { tr->ptr = tr->end; return 1; }

    switch (hi) {
        case 0x80: {   // Note Off
            voice_note_off(ch, tr->ptr[0] & 0x7F);
            tr->ptr += 2;
            break;
        }
        case 0x90: {   // Note On (velocity 0 = Note Off)
            uint8_t note = tr->ptr[0]; uint8_t vel = tr->ptr[1] & 0x7F;
            tr->ptr += 2;
            if (note > 127) break;
            if (vel == 0) { voice_note_off(ch, note); break; }

            int instr; uint32_t hz;
            if (ch == 9) drum_voice(note, &instr, &hz);
            else         { instr = gm_to_instr(chan_program[ch]); hz = note_hz[note]; }

            // Comprime a dinamica: velocity 1..127 vira 40..127 (so ~10 dB de diferenca). Musica
            // classica tem muita nota fraca, e no OPL a nota fraca some perto das fortes.
            int vv = 40 + vel * 87 / 127;
            int amp = (vv * chan_vol[ch] / 100) * chan_expr[ch] / 127;
            if (amp > 127) amp = 127;
            int volp = amp_to_vol(amp);
            if (volp <= 0) break;                         // inaudivel: nem gasta uma voz
            int v = voice_alloc(ch, note, instr, volp);
            sound_note_on(v, hz, volp, instr);
            break;
        }
        case 0xA0: tr->ptr += 2; break;   // Poly Aftertouch — ignora
        case 0xB0: {                       // Control Change
            uint8_t cc = tr->ptr[0] & 0x7F, val = tr->ptr[1] & 0x7F;
            tr->ptr += 2;
            if      (cc == 7)  chan_vol[ch]  = val;
            else if (cc == 11) chan_expr[ch] = val;
            else if (cc == 64) {
                int down = val >= 64;
                if (chan_pedal[ch] && !down) { chan_pedal[ch] = 0; voice_pedal_up(ch); }
                else chan_pedal[ch] = (uint8_t)down;
            }
            else if (cc == 120 || cc == 123) {            // todas as notas desligadas
                for (int i = 0; i < nvoices; i++)
                    if (voices[i].active && voices[i].midi_ch == ch) voice_release(i);
            }
            else if (cc == 121) { chan_vol[ch] = 100; chan_expr[ch] = 127; chan_pedal[ch] = 0; }  // reset
            break;
        }
        case 0xC0:                         // Program Change
            chan_program[ch] = tr->ptr[0];
            tr->ptr += 1;
            break;
        case 0xD0: tr->ptr += 1; break;   // Channel Aftertouch — ignora
        case 0xE0: tr->ptr += 2; break;   // Pitch Bend — ignora
        default:
            // Status desconhecido — aborta a track por segurança
            return 1;
    }
    return 0;
}

// ----------------------------------------------------------------
// Reprodução principal
// ----------------------------------------------------------------
static void midi_play_mem(const char *name, const uint8_t *data, uint32_t fsize);

void midi_play(const char *arg, char drive) {
    (void)drive;
    while (*arg == ' ') arg++;
    if (!*arg) { terminal_writestring("Uso: midi <arquivo.mid>\n"); return; }

    char path[128];
    if (vfs_default_ext(arg, "mid", path, sizeof path) < 0) { terminal_writestring("Nome invalido.\n"); return; }

    const uint8_t *data; uint32_t fsize; void *rel;
    int rc = vfs_load(path, &data, &fsize, &rel);
    if (rc < 0 || fsize < 14) {
        if (rc == 0) vfs_release(rel);
        terminal_writestring("Arquivo MIDI nao encontrado ou invalido.\n");
        return;
    }
    midi_play_mem(path, data, fsize);
    vfs_release(rel);                 // a musica ja acabou (ou foi interrompida)
}

static void midi_play_mem(const char *name, const uint8_t *data, uint32_t fsize) {

    const uint8_t *p = data;
    const uint8_t *fend = data + fsize;

    // ---- Header MThd ----
    if (p[0]!='M'||p[1]!='T'||p[2]!='h'||p[3]!='d') { terminal_writestring("Nao e um arquivo MIDI (sem MThd).\n"); return; }
    uint32_t hlen = rd_u32(p+4);
    uint16_t format   = rd_u16(p+8);
    uint16_t nchunks  = rd_u16(p+10);
    uint16_t division = rd_u16(p+12);
    p += 8 + hlen;

    if (division & 0x8000) {
        terminal_writestring("Aviso: timecode SMPTE nao suportado, usando tempo padrao.\n");
        division = 96;   // fallback razoavel
    }
    if (division == 0) division = 96;

    if (nchunks > MIDI_MAX_TRACKS) {
        terminal_writestring("Aviso: MIDI tem mais tracks que o suportado, tocando as primeiras 8.\n");
        nchunks = MIDI_MAX_TRACKS;
    }

    // ---- Localiza cada chunk MTrk ----
    ntracks = 0;
    const uint8_t *scan = p;
    while (scan + 8 <= fend && ntracks < MIDI_MAX_TRACKS) {
        if (scan[0]!='M'||scan[1]!='T'||scan[2]!='r'||scan[3]!='k') break;
        uint32_t tlen = rd_u32(scan+4);
        const uint8_t *tstart = scan + 8;
        const uint8_t *tend   = tstart + tlen;
        if (tend > fend) tend = fend;

        tracks[ntracks].ptr = tstart;
        tracks[ntracks].end = tend;
        tracks[ntracks].running_status = 0;
        tracks[ntracks].active = 1;
        tracks[ntracks].next_tick = rd_vlq(&tracks[ntracks].ptr, tend);
        ntracks++;

        scan = tend;
    }

    if (ntracks == 0) { terminal_writestring("Nenhuma track valida encontrada.\n"); return; }

    for (int i = 0; i < 16; i++) {
        chan_program[i] = 0; chan_vol[i] = 100; chan_expr[i] = 127; chan_pedal[i] = 0;
    }
    nvoices = sound_voice_count();
    if (nvoices > MIDI_MAX_VOICES) nvoices = MIDI_MAX_VOICES;
    voice_free_all();
    g_tempo_us = 500000;
    g_ext = sound_ext_instr();
    clk_start_ms = timer_get_ticks();
    clk_ms = 0; clk_us_frac = 0;

    terminal_writestring("Tocando ");
    terminal_writestring(name);
    terminal_writestring(" (formato ");
    terminal_putchar((char)('0' + (format>9?9:format)));
    terminal_writestring(", "); 
    { char nb[8]; int ni=0; int v=ntracks; if(v==0)nb[ni++]='0'; while(v>0){nb[ni++]=(char)('0'+v%10);v/=10;} for(int k=ni-1;k>=0;k--) terminal_putchar(nb[k]); }
    terminal_writestring(" tracks) - ESC para parar\n");

    uint32_t last_tick = 0;
    int aborted = 0;

    while (!aborted) {
        // Acha a track ativa com menor next_tick
        int sel = -1;
        uint32_t best = 0;
        for (int i = 0; i < ntracks; i++) {
            if (!tracks[i].active) continue;
            if (sel < 0 || tracks[i].next_tick < best) { sel = i; best = tracks[i].next_tick; }
        }
        if (sel < 0) break;   // todas as tracks terminaram

        // Espera até o tick do proximo evento (relogio absoluto, sem acumular erro)
        if (best > last_tick) clk_advance(best - last_tick, division);
        last_tick = best;
        if (clk_wait()) { aborted = 1; break; }

        Track *tr = &tracks[sel];
        int eot = process_event(tr, sel);

        if (eot || tr->ptr >= tr->end) {
            tr->active = 0;
        } else {
            uint32_t delta = rd_vlq(&tr->ptr, tr->end);
            tr->next_tick += delta;
        }
    }

    voice_free_all();

    if (aborted) terminal_writestring("Reproducao interrompida.\n");
    else         terminal_writestring("Fim da musica.\n");
}
