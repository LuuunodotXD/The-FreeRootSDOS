// power.h -- desligar o PC
#ifndef POWER_H
#define POWER_H

// Desliga pelo ACPI (estado S5); se nao der, tenta as portas de emuladores (QEMU, Bochs, VirtualBox).
// So volta se nenhum jeito funcionou: quem chama deve ter um plano B (ex.: reiniciar).
void power_off(void);

#endif
