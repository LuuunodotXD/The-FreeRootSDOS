#ifndef NETCMD_H
#define NETCMD_H

#include <stdint.h>

// Função que grava um arquivo (o seu drv_write). Retorna >= 0 se deu certo.
typedef int (*net_save_fn)(const char *name, const char *ext, const char *data, uint32_t len);

// Registra quem grava os arquivos do wget. Chame uma vez na inicialização do shell:
//     net_set_save(drv_write);
void net_set_save(net_save_fn fn);

// Gravacao em partes, sem limite de tamanho de arquivo (so o espaco do disco): o wget
// chama begin() uma vez, append() a cada pedaco que chega e end() no final.
// Todas devolvem >= 0 se deu certo e um valor negativo se falhou.
typedef struct {
    int (*begin)(const char *name, const char *ext);   // cria (ou zera) o arquivo
    int (*append)(const char *data, uint32_t len);     // acrescenta len bytes no fim dele
    int (*end)(void);                                  // fecha o arquivo e confirma
    void (*abort)(void);                               // desiste no meio (pode ser 0): descarta o que veio
} net_stream_t;

// Liga a gravacao em partes. A struct precisa continuar valida (use static).
// Se estiver ligada, o wget usa ela em vez do buffer de net_set_save.
void net_set_save_stream(const net_stream_t *fs);

// Trata os comandos de rede do shell: ifconfig, arping, ping, wget e open.
// No seu shell, chame:   if (net_shell_command(cmd)) return 1;
// Retorna 1 se o comando era um desses (e já foi executado), 0 se não é com a gente.
int net_shell_command(const char *cmd);

#endif
