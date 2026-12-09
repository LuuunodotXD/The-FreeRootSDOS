#ifndef KEYBOARD_H
#define KEYBOARD_H

#include <stdint.h>

// Teclas especiais (>= 0x80)
#define KEY_LEFT    0x80
#define KEY_RIGHT   0x81
#define KEY_HOME    0x82
#define KEY_END     0x83
#define KEY_DEL     0x84
#define KEY_UP      0x85
#define KEY_DOWN    0x86

#define KEY_PGUP    0x87
#define KEY_PGDN    0x88

// Teclas extras: so chegam depois de keyboard_set_extended(1) (o Balloon liga ao abrir),
// pra o modo texto continuar recebendo exatamente os mesmos codigos de antes.
#define KEY_INS      0x89
#define KEY_MENU     0x8A   // tecla de menu de contexto (ou Shift+F10)
#define KEY_WIN      0x8B   // tecla Windows/Super (ou Ctrl+Esc)
#define KEY_ALT_TAB  0x8C   // Alt+Tab
#define KEY_BACKTAB  0x8D   // Shift+Tab
#define KEY_F1       0x90   // F1..F12 = 0x90..0x9B (sem Alt: Alt+Fn continua trocando de terminal)
#define KEY_F2       0x91
#define KEY_F3       0x92
#define KEY_F4       0x93
#define KEY_F5       0x94
#define KEY_F6       0x95
#define KEY_F7       0x96
#define KEY_F8       0x97
#define KEY_F9       0x98
#define KEY_F10      0x99
#define KEY_F11      0x9A
#define KEY_F12      0x9B

// Alt+letra (so no modo GUI): KEY_ALT_LETTER + (0 para 'a' ... 25 para 'z')
#define KEY_ALT_LETTER 0xC0

// Ctrl+letra retorna o código de controle ASCII (1-26)
// Constantes nomeadas para os mais usados
#define KEY_CTRL_S  0x13   // Ctrl+S = 19
#define KEY_CTRL_Q  0x11   // Ctrl+Q = 17
#define KEY_CTRL_D  0x04
#define KEY_ESC     0x1B

// Alt+Fn (terminais 0-7)
#define KEY_ALT_F1   0xA0
#define KEY_ALT_F2   0xA1
#define KEY_ALT_F3   0xA2
#define KEY_ALT_F4   0xA3
#define KEY_ALT_F5   0xA4
#define KEY_ALT_F6   0xA5
#define KEY_ALT_F7   0xA6
#define KEY_ALT_F8   0xA7
// Ctrl+Alt+Fn (terminais 8-F)
#define KEY_CTRL_ALT_F1  0xB0
#define KEY_CTRL_ALT_F2  0xB1
#define KEY_CTRL_ALT_F3  0xB2
#define KEY_CTRL_ALT_F4  0xB3
#define KEY_CTRL_ALT_F5  0xB4
#define KEY_CTRL_ALT_F6  0xB5
#define KEY_CTRL_ALT_F7  0xB6
#define KEY_CTRL_ALT_F8  0xB7

// Liga/desliga as teclas extras acima (PgUp/PgDn, Ins, Menu, Win, Alt+Tab, Shift+Tab, F1-F12)
void keyboard_set_extended(int on);

int  getchar(void);
int  getchar_nonblock(void);
int  keyboard_available(void);
void keyboard_irq(void);
void keyboard_poll(void);   // le o 8042 se ficou byte parado (IRQ perdida); ja e chamada por available/getchar

// Entrada vinda de fora do 8042 (teclado USB): injeta um scancode set 1 no mesmo decodificador
// do PS/2. ext = 1 manda o prefixo 0xE0 antes (setas, Del, Ctrl/Alt direitos...).
void keyboard_feed(int ext, uint8_t sc);

#endif
