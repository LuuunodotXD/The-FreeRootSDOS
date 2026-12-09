#ifndef TTY_H
#define TTY_H

#include <stdint.h>

#define TTY_MAX       16    // 0x0-0xF
#define TTY_COLS      80
#define TTY_ROWS      25
#define TTY_HIST_MAX  10
#define TTY_HIST_LEN  256
#define TTY_NAME_LEN  11
#define TTY_CWD_N     2     // pastas guardadas por terminal: C: e H: (as unidades que nunca somem)
#define TTY_CWD_LEN   64

// Estado de um terminal
typedef struct {
    uint16_t buf[TTY_COLS * TTY_ROWS]; // buffer VGA
    int      cursor_x, cursor_y;
    uint8_t  fg, bg;
    int      active;        // 1 = pode ser aberto
    int      killed;        // 1 = bloqueado (kill vindo do tty.var): nao abre
    int      started;       // 1 = ja foi iniciado (run so executa uma vez)
    char     drive;         // unidade ativa neste terminal ('A', 'B', 'C' ou 'H')
    char     cwd[TTY_CWD_N][TTY_CWD_LEN];   // pasta de C: e de H: neste terminal ("/a/b")
    int      show_time;
    int      show_drive;
    char     name[TTY_NAME_LEN + 1];        // nome que o usuario deu ("" = padrao "ttyN")
    char     run_cmd[256];  // comando a executar no primeiro start
    char     hist[TTY_HIST_MAX][TTY_HIST_LEN];
    int      hist_count;
    int      hist_head;
} tty_t;

// Inicializa todos os terminais e carrega C:/.VAR/TTY.VAR (depois do vfs_init)
void    tty_init(void);

// Troca para terminal N. Salva estado atual, restaura N.
// Retorna 0 ok, -1 nao existe/killed
int     tty_switch(int n);

// Terminal corrente
int     tty_current(void);
tty_t  *tty_get(int n);
tty_t  *tty_active(void);  // retorna o terminal ativo

// 1 se o terminal n esta aberto (ativo e nao bloqueado)
int     tty_exists(int n);

// Abre um terminal limpo (sem trocar pra ele). n < 0 = o primeiro livre.
// Devolve o numero aberto, ou -1 se nao deu (invalido, bloqueado ou nao ha vaga).
int     tty_open(int n);

// Fecha o terminal n e joga fora o estado dele (inclusive as variaveis locais).
// 0 = ok, -1 = invalido / ja fechado, -2 = e o terminal 0 (esse nao fecha)
int     tty_close(int n);

// Nome mostrado ("ttyN" se o usuario nao deu um). tty_set_name aceita letras, numeros, _ e -.
const char *tty_name(int n);
int     tty_set_name(int n, const char *name);     // 0 ou -1 (invalido)
int     tty_set_run(int n, const char *cmd);       // comando da primeira abertura; 0 ou -1

// Pasta atual de C: e H: de cada terminal (o shell chama ao trocar)
void    tty_save_cwds(tty_t *t);
void    tty_restore_cwds(const tty_t *t);

// Grava a configuracao (quais abrem, nomes, comandos) em C:/.VAR/TTY.VAR. 0 ou erro do vfs.
int     tty_save_config(void);

// Salva o buffer VGA atual para o terminal corrente
void    tty_save(void);

// Restaura o buffer VGA do terminal N para a tela
void    tty_restore(int n);

// 1 so na primeira vez que o terminal n entra em uso (e marca como iniciado). O shell usa pra
// carregar as variaveis locais e os scripts de profile antes do run_cmd.
int     tty_first_start(int n);

// Executa o run_cmd do terminal n (chamado na primeira entrada)
// Retorna 1 se executou, 0 se nao tem comando ou ja executou
int     tty_run_init(int n);

// Teclas Alt+Fn
#define KEY_ALT_F1   0xA0
#define KEY_ALT_F2   0xA1
#define KEY_ALT_F3   0xA2
#define KEY_ALT_F4   0xA3
#define KEY_ALT_F5   0xA4
#define KEY_ALT_F6   0xA5
#define KEY_ALT_F7   0xA6
#define KEY_ALT_F8   0xA7
#define KEY_CTRL_ALT_F1  0xB0
#define KEY_CTRL_ALT_F2  0xB1
#define KEY_CTRL_ALT_F3  0xB2
#define KEY_CTRL_ALT_F4  0xB3

#endif
