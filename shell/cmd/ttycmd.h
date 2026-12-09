#ifndef TTYCMD_H
#define TTYCMD_H

// tty (list, new, switch, kill, name, run, save) e exit. Devolve 1 se a linha era um desses
// comandos (e ja rodou), 0 se nao e com a gente.
int tty_shell_command(const char *cmd);

// Pede pro shell trocar de terminal assim que o comando atual terminar (definida no shell.c).
void shell_request_tty_switch(int n);

#endif
