#ifndef MIDIPLAY_H
#define MIDIPLAY_H

// Toca um arquivo .mid (Standard MIDI File, formato 0 ou 1, até 8 tracks)
// usando o HAL de som ativo (sound_note_on/off — SB16 OPL3, AdLib OPL2 ou
// PC Speaker, o que estiver detectado).
//
// arg   = argumento cru do comando ("midi arquivo.mid")
// drive = drive ativo ('A' ou 'H')
//
// Bloqueia até o fim da música ou até o usuário pressionar ESC.
// Imprime progresso/erros no terminal.
void midi_play(const char *arg, char drive);

#endif
