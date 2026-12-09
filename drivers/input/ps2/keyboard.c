// keyboard.c
#include <stdint.h>
#include "keyboard.h"
#include "io.h"
#include "usb.h"

// ----------------------------------------------------------------
// Ring buffer
// ----------------------------------------------------------------

#define KBUF_SIZE 64

static volatile int kbuf[KBUF_SIZE];   // int para armazenar KEY_* > 127
static volatile int kbuf_head = 0;
static volatile int kbuf_tail = 0;

static void kbuf_put(int val) {
    int next = (kbuf_head + 1) % KBUF_SIZE;
    if (next != kbuf_tail) {
        kbuf[kbuf_head] = val;
        kbuf_head = next;
    }
}

// ----------------------------------------------------------------
// Tabelas de scancode — layout US QWERTY completo
// ----------------------------------------------------------------

// Tecla normal (sem shift)
static const char sc_normal[58] = {
/*00*/  0,
/*01*/  27,           // Esc
/*02*/  '1','2','3','4','5','6','7','8','9','0',
/*0C*/  '-','=',
/*0E*/  '\b',         // Backspace
/*0F*/  '\t',         // Tab
/*10*/  'q','w','e','r','t','y','u','i','o','p',
/*1A*/  '[',']',
/*1C*/  '\n',         // Enter
/*1D*/  0,            // Ctrl esquerdo
/*1E*/  'a','s','d','f','g','h','j','k','l',
/*27*/  ';',
/*28*/  '\'',
/*29*/  '`',
/*2A*/  0,            // Shift esquerdo
/*2B*/  '\\',
/*2C*/  'z','x','c','v','b','n','m',
/*33*/  ',','.','/',
/*36*/  0,            // Shift direito
/*37*/  '*',          // Keypad *
/*38*/  0,            // Alt esquerdo
/*39*/  ' '           // Space
};

// Tecla com Shift
static const char sc_shifted[58] = {
/*00*/  0,
/*01*/  27,
/*02*/  '!','@','#','$','%','^','&','*','(',')',
/*0C*/  '_','+',
/*0E*/  '\b',
/*0F*/  '\t',
/*10*/  'Q','W','E','R','T','Y','U','I','O','P',
/*1A*/  '{','}',
/*1C*/  '\n',
/*1D*/  0,
/*1E*/  'A','S','D','F','G','H','J','K','L',
/*27*/  ':',
/*28*/  '"',
/*29*/  '~',
/*2A*/  0,
/*2B*/  '|',
/*2C*/  'Z','X','C','V','B','N','M',
/*33*/  '<','>','?',
/*36*/  0,
/*37*/  '*',
/*38*/  0,
/*39*/  ' '
};

// ----------------------------------------------------------------
// Estado do teclado
// ----------------------------------------------------------------

static volatile int shift_held    = 0;
static volatile int caps_lock     = 0;
static volatile int ctrl_held     = 0;  // 1 se Ctrl pressionado
static volatile int alt_held      = 0;  // 1 se Alt pressionado
static volatile int ext_pending   = 0;
static volatile int kb_extended   = 0;  // 1 = emite as teclas extras (GUI)

void keyboard_set_extended(int on) { kb_extended = on; }

// ----------------------------------------------------------------
// IRQ1 handler — chamado pelo stub em idt.c
// ----------------------------------------------------------------

// Decodifica um byte do teclado. E o corpo do antigo keyboard_irq, agora sem o EOI,
// pra poder ser chamado tanto pela IRQ1 quanto pela rede de seguranca (keyboard_poll).
// Os "return" daqui so saem desta funcao; quem chama manda o EOI.
static void kb_handle(uint8_t sc) {

    // Prefixo de tecla estendida (setas, Home, End, Del, etc.)
    if (sc == 0xE0) {
        ext_pending = 1;
        
        return;
    }

    // Key release (bit 7 set)
    if (sc & 0x80) {
        uint8_t rel = sc & 0x7F;
        if (rel == 0x2A || rel == 0x36) shift_held = 0;
        if (rel == 0x1D) ctrl_held = 0;
        if (rel == 0x38) alt_held  = 0;
        if (ext_pending) ext_pending = 0;
        
        return;
    }

    // Tecla estendida (segundo byte após 0xE0)
    if (ext_pending) {
        ext_pending = 0;
        int key = 0;
        switch (sc) {
            case 0x4B: key = KEY_LEFT;  break;
            case 0x4D: key = KEY_RIGHT; break;
            case 0x47: key = KEY_HOME;  break;
            case 0x4F: key = KEY_END;   break;
            case 0x53: key = KEY_DEL;   break;
            case 0x48: key = KEY_UP;    break;
            case 0x50: key = KEY_DOWN;  break;
            case 0x1C: key = '\n';      break;               // Enter do teclado numerico
            case 0x1D: ctrl_held = 1;   break;               // Ctrl direito
            case 0x38: alt_held  = 1;   break;               // Alt direito (AltGr)
            case 0x49: if (kb_extended) key = KEY_PGUP; break;
            case 0x51: if (kb_extended) key = KEY_PGDN; break;
            case 0x52: if (kb_extended) key = KEY_INS;  break;
            case 0x5D: if (kb_extended) key = KEY_MENU; break;
            case 0x5B: case 0x5C: if (kb_extended) key = KEY_WIN; break;
        }
        if (key) kbuf_put(key);
        
        return;
    }


    // Alt press (esquerdo = 0x38)
    if (sc == 0x38) { alt_held = 1;  return; }

    // Ctrl press (esquerdo = 0x1D)
    if (sc == 0x1D) { ctrl_held = 1;  return; }

    // Shift press
    if (sc == 0x2A || sc == 0x36) { shift_held = 1;  return; }

    // Caps Lock toggle
    if (sc == 0x3A) { caps_lock ^= 1;  return; }

    // Teclas extras (so com o modo GUI ligado)
    if (kb_extended) {
        if (sc == 0x0F && alt_held)   { kbuf_put(KEY_ALT_TAB);  return; }
        if (sc == 0x0F && shift_held) { kbuf_put(KEY_BACKTAB);  return; }
        if (sc == 0x01 && ctrl_held)  { kbuf_put(KEY_WIN);      return; }
        if (!alt_held) {
            int fn = -1;
            if (sc >= 0x3B && sc <= 0x44) fn = sc - 0x3B;     // F1..F10
            else if (sc == 0x57) fn = 10;                       // F11
            else if (sc == 0x58) fn = 11;                       // F12
            if (fn >= 0) {
                if (fn == 9 && shift_held) kbuf_put(KEY_MENU);  // Shift+F10 = menu de contexto
                else if (!ctrl_held)       kbuf_put(KEY_F1 + fn);
                
                return;
            }
        }
    }

    // Alt+letra (so com o modo GUI ligado): serve de atalho dos menus da barra
    if (kb_extended && alt_held && !ctrl_held && sc < sizeof(sc_normal)) {
        char l = sc_normal[sc];
        if (l >= 'a' && l <= 'z') {
            kbuf_put(KEY_ALT_LETTER + (l - 'a'));
            
            return;
        }
    }

    // Alt+Fn e Ctrl+Alt+Fn -> terminais (F1-F8 = scancodes 0x3B-0x42)
    if (alt_held && sc >= 0x3B && sc <= 0x42) {
        int fn = sc - 0x3B;
        kbuf_put(ctrl_held ? (0xB0 + fn) : (0xA0 + fn));
        
        return;
    }

    // Ctrl+letra: retorna codigo de controle ASCII (1-26)
    if (ctrl_held && sc < sizeof(sc_normal)) {
        char c = sc_normal[sc];
        if (c >= 'a' && c <= 'z') { kbuf_put(c - 'a' + 1);  return; }
        if (c >= 'A' && c <= 'Z') { kbuf_put(c - 'A' + 1);  return; }
    }

    // Alt+F1..F8 → troca de terminal
    if (alt_held && sc >= 0x3B && sc <= 0x42) {
        kbuf_put(KEY_ALT_F1 + (sc - 0x3B));
         return;
    }

    // Tecla normal: decide normal vs shifted
    if (sc < sizeof(sc_normal)) {
        char c = sc_normal[sc];
        if (c) {
            int use_shift = shift_held;
            // Caps lock inverte shift para letras
            if (c >= 'a' && c <= 'z') use_shift ^= caps_lock;
            if (use_shift && sc < sizeof(sc_shifted) && sc_shifted[sc])
                c = sc_shifted[sc];
            kbuf_put((int)(unsigned char)c);
        }
    }

    
}


// Registrador de status do 8042: bit 0 = ha byte pra ler em 0x60; bit 5 = o byte e do mouse
#define KBC_STATUS  0x64
#define KBC_OBF     0x01
#define KBC_AUX     0x20

void keyboard_irq(void) {
    // So le o byte se ele existe e e do teclado. Antes lia 0x60 sempre: com o mouse PS/2 no
    // mesmo controlador, um byte do mouse virava "scancode" (modificador preso, 0xE0 falso
    // engolindo a proxima tecla) e uma IRQ repetida lia lixo.
    uint8_t st = inb(KBC_STATUS);
    if ((st & KBC_OBF) && !(st & KBC_AUX))
        kb_handle(inb(0x60));
    outb(0x20, 0x20);
}

// Injeta um scancode (usado pelo teclado USB). Mesmo cuidado do poll: interrupcoes
// desligadas durante a decodificacao, pra nao embaralhar com a IRQ1 do teclado PS/2.
void keyboard_feed(int ext, uint8_t sc) {
    uint32_t fl;
    asm volatile ("pushf; pop %0; cli" : "=r"(fl) : : "memory");
    if (ext) kb_handle(0xE0);
    kb_handle(sc);
    asm volatile ("push %0; popf" : : "r"(fl) : "memory", "cc");
}

// Rede de seguranca contra IRQ1 perdida: o 8042 so gera uma nova IRQ depois que o byte
// anterior e lido, e a IRQ e por borda. Se uma borda se perder (interrupcoes desligadas
// por um tempo, PIC mascarado sem querer), o byte fica la parado e o teclado "morre" ate
// alguem ler. Chamada de dentro de keyboard_available() e do getchar(), que o terminal e o
// Balloon ja chamam o tempo todo.
void keyboard_poll(void) {
    usb_poll();                         // teclado/mouse USB tambem andam por aqui
    uint32_t fl;
    asm volatile ("pushf; pop %0; cli" : "=r"(fl) : : "memory");
    uint8_t st = inb(KBC_STATUS);
    if ((st & KBC_OBF) && !(st & KBC_AUX))
        kb_handle(inb(0x60));
    asm volatile ("push %0; popf" : : "r"(fl) : "memory", "cc");
}

// ----------------------------------------------------------------
// ----------------------------------------------------------------
// keyboard_available -- nao bloqueia, retorna 1 se ha tecla
// ----------------------------------------------------------------

int keyboard_available(void) {
    keyboard_poll();
    return kbuf_head != kbuf_tail;
}

// getchar — bloqueia até ter dado no buffer
// ----------------------------------------------------------------

int getchar(void) {
    while (kbuf_head == kbuf_tail) {
        keyboard_poll();
        if (kbuf_head != kbuf_tail) break;
        asm volatile ("hlt");               // acorda com qualquer IRQ (o timer tambem)
    }
    int val = kbuf[kbuf_tail];
    kbuf_tail = (kbuf_tail + 1) % KBUF_SIZE;
    return val;
}

// getchar_nonblock — retorna o próximo caractere sem bloquear (-1 se vazio)
// ----------------------------------------------------------------

int getchar_nonblock(void) {
    if (kbuf_head == kbuf_tail) keyboard_poll();
    if (kbuf_head == kbuf_tail) return -1;
    int val = kbuf[kbuf_tail];
    kbuf_tail = (kbuf_tail + 1) % KBUF_SIZE;
    return val;
}
