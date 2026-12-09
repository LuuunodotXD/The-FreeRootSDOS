#ifndef SOUND_H
#define SOUND_H
#include <stdint.h>

// Instrumentos genéricos (compatíveis com valores AdLib)
#define SOUND_PIANO  0
#define SOUND_FLUTE  1
#define SOUND_BELL   2
#define SOUND_BASS   3
#define SOUND_CLICK  4
// Timbres extras: so existem nos drivers que avisam suporte (campo ext_instr).
// Os outros drivers continuam recebendo so 0-4, como antes.
#define SOUND_ORGAN    5
#define SOUND_STRINGS  6
#define SOUND_BRASS    7
#define SOUND_GUITAR   8
#define SOUND_DRUM_BD  9    // bumbo
#define SOUND_DRUM_SD  10   // caixa
#define SOUND_DRUM_HH  11   // chimbal
#define SOUND_DRUM_CY  12   // prato
#define SOUND_DRUM_TOM 13   // tom

typedef struct {
    const char *name;
    int   (*init)(void);
    int   (*present)(void);
    void  (*note_on) (int ch, uint32_t hz, int vol, int instr);
    void  (*note_off)(int ch);
    void  (*beep)    (uint32_t hz, int vol);
    void  (*sfx_open)(void);
    void  (*sfx_close)(void);
    void  (*sfx_error)(void);
    int   ext_instr;          // 1 = entende os timbres 5-13 (deixar de fora = 0)
    int   voices;             // vozes simultaneas (deixar de fora = 9)
} SoundDriver;

void        sound_register(SoundDriver *drv);
void        sound_init(void);
int         sound_present(void);
const char *sound_driver_name(void);
int         sound_voice_count(void);   // quantas notas ao mesmo tempo o driver ativo toca
int         sound_ext_instr(void);     // o driver ativo entende os timbres extras?

void sound_note_on (int ch, uint32_t hz, int vol, int instr);
void sound_note_off(int ch);
void sound_beep    (uint32_t hz, int vol);
void sound_sfx_open(void);
void sound_sfx_close(void);
void sound_sfx_error(void);
#endif
