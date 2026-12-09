#ifndef TARCMD_H
#define TARCMD_H

// Trata o comando tar (c = criar, t = listar, x = extrair). Le .tar e .tar.gz/.tgz.
// Devolve 1 se o comando era o tar (e ja rodou), 0 se nao e com a gente.
int tar_shell_command(const char *cmd);

#endif
