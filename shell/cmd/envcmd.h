#ifndef ENVCMD_H
#define ENVCMD_H

// set, export, unset, env e a atribuicao direta (NOME=valor). Devolve 1 se a linha era um desses
// comandos (e ja rodou), 0 se nao e com a gente.
int env_shell_command(const char *cmd);

#endif
