#ifndef PIPECMD_H
#define PIPECMD_H

#include <stdint.h>

// Pipes e redirecionamento: "cmd1 | cmd2 | cmd3", "cmd > arq", "cmd >> arq".
// Os operadores precisam ter espaco dos dois lados (" | ", " > ", " >> "), assim textos com
// esses caracteres no meio de uma palavra continuam funcionando. "write" e "append" nunca sao
// divididos, porque o resto da linha e o texto que vai pro arquivo.
//
// Devolve 1 se a linha tinha pipe/redirecionamento (e ja foi executada), 0 se e um comando comum.
int pipeline_run(const char *line, int (*exec)(const char *cmd));

// Entrada de um comando dentro de um pipe: NULL quando nao ha pipe alimentando ele.
const uint8_t *pipe_stdin(uint32_t *len);

// A saida deste comando esta sendo capturada (pipe/redirecionamento)? Ex.: o "more" nao pagina.
int pipe_stdout_captured(void);

// Fonte de dados dos filtros (grep, sort, wc...): o arquivo 'path' ou, se path for vazio, o pipe.
typedef struct { const uint8_t *d; uint32_t n; void *rel; } sh_in_t;
// 0 = ok; <0 = ja escreveu o erro na tela. Sem path e sem pipe, escreve o uso e devolve -1.
int  sh_in_open(const char *who, const char *path, sh_in_t *in);
void sh_in_close(sh_in_t *in);

#endif
