#ifndef MULTICMD_H
#define MULTICMD_H

// del, md/mkdir, rmdir/rd, copy e move com varios argumentos, curingas (* e ?) e opcoes.
// Devolve 1 se a linha era um desses comandos (e ja rodou), 0 se nao e com a gente.
int multi_shell_command(const char *cmd);

#endif
