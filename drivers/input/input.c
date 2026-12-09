// drivers/input/input.c
#include "input.h"
#include "usb.h"

// PS/2 ja e inicializado em idt_init(). Aqui entra o USB (teclado e mouse), que precisa
// do timer rodando e da memoria; chamar depois de idt_init()/kmalloc_init().
void input_init(void) {
    usb_init();
}
