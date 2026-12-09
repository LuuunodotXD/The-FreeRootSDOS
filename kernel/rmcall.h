// rmcall.h -- chama a BIOS (INT 10h) a partir do modo protegido
//
// Por que existe: em placas de video modernas (Intel HD, etc) ligadas por HDMI/DVI/DP, so a
// BIOS de video sabe configurar o clock e a saida de verdade. Programar os registradores VGA
// na mao muda o modo "no papel" mas o monitor fica sem sinal. A solucao e voltar ao modo
// real por um instante, chamar INT 10h e voltar.
//
// Como funciona: um pedacinho de codigo (a "thunk") e copiado pra 0x1000, desliga o modo
// protegido, chama a BIOS com as interrupcoes desligadas e religa tudo como estava.
// Usa a faixa 0x1000-0x1FFF (codigo + dados + pilha de 16 bits); o kernel nao usa essa area.
#ifndef RMCALL_H
#define RMCALL_H
#include <stdint.h>

// Executa INT 10h com AX/BX/CX dados. Devolve o AX que a BIOS retornou (0..65535).
// Devolve -1 se a chamada nao pode ser feita (modo desligado com rm_enable(0)).
int rm_int10(uint16_t ax, uint16_t bx, uint16_t cx);

// Liga/desliga o uso da BIOS (se desligado, o driver VGA cai pro metodo direto nos registradores)
void rm_enable(int on);
int  rm_enabled(void);

#endif
