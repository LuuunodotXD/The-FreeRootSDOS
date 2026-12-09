#ifndef FASM_H
#define FASM_H

// Monta <name>.asm (fonte, texto) e grava <name>.bin (binário x86-32
// flat, ring 0, compatível com a execução via "arquivo" no shell,
// que carrega .bin em 0x20000 e executa com `call`).
//
// Instruções: mov/add/sub/cmp/and/or/xor, mul/div, shl/shr, lea, movzx, lock, cmpxchg/xadd,
// prefixo de segmento [fs:reg],
// jmp/jcc, call/ret, push/pop, int, nop, hlt, cld, in/out,
// rep stosb, rep movsb.
// Diretivas: db (números, 'c', "strings"), resb, equ.
// Registradores: 32 bits (eax..edi) e 8 bits (al,cl,dl,bl,ah,ch,dh,bh).
// Endereçamento de memória: [reg], [reg+disp], [reg-disp], [imm32],
// [rótulo], [rótulo+N], com "byte" opcional: byte [esi].
// Rótulos usados como valor absoluto já incluem FASM_LOAD_BASE (0x20000).
//
// arg   = argumento cru do comando ("fasm arquivo.asm")
// drive = drive ativo ('A' ou 'H')
//
// Imprime progresso/erros no terminal. Não retorna código de erro —
// uso é sempre interativo via shell.
void fasm_assemble(const char *arg, char drive);

#endif
