#ifndef RUNSILENT_H
#define RUNSILENT_H

// Os caminhos sao do VFS: "foo.bin" (pasta atual da unidade ativa), "A:/jogos/foo.bin"...

// Executa <path>.bin em 0x20000 — mesmo mecanismo do comando "arquivo"
// do shell, mas sem escrever nada no terminal de texto.
//
// AVISO: não existe scheduler nem multitarefa neste OS. Esta chamada
// BLOQUEIA a thread atual (inclusive a GUI, se chamada de dentro da
// Balloon) até o programa executar `ret`. Um .bin com loop infinito
// (ex.: "hang: jmp hang") trava o sistema inteiro — não há como
// interromper de fora. Use com programas que retornam de verdade.
//
// Retorna 1 se executou, 0 se o arquivo não foi encontrado ou está vazio.
int run_bin_silent(const char *path);

// Executa cada linha de <name>.cha via parse_and_execute() — o mesmo
// interpretador do shell. Como o terminal de texto (0xB8000) não é
// visível em modo gráfico (Balloon usa VGA 12h), a saída dos comandos
// já fica naturalmente invisível — não precisa suprimir nada.
//
// Retorna 1 se executou, 0 se o arquivo não foi encontrado.
int run_cha_silent(const char *path);

// Detecta a extensão (.bin ou .cha, cai para .bin se extensão vazia)
// e despacha para a função certa.
// Retorna 1 se executou algo, 0 se extensão não reconhecida ou arquivo ausente.
int run_program_silent(const char *path);

#endif
