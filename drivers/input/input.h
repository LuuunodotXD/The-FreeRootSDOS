// drivers/input/input.h
#ifndef INPUT_H
#define INPUT_H
#include "keyboard.h"
#include "mouse.h"
void input_init(void);  // liga o USB (PS/2 ja e inicializado em idt_init())
#endif
