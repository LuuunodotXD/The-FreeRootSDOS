#ifndef TEXTCMD_H
#define TEXTCMD_H

// more, grep, head, tail, wc, sort, uniq, cmp, diff, echo e touch.
// Devolve 1 se a linha era um desses comandos (e ja rodou), 0 se nao e com a gente.
int text_shell_command(const char *cmd);

#endif
