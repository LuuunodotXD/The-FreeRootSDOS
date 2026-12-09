#ifndef HTTP_H
#define HTTP_H
#include <stdint.h>

#define HTTP_MAX_REDIRECTS  5
#define HTTP_HOST_MAX       128
#define HTTP_PATH_MAX       512

// Chamado a cada pedaço do corpo da resposta (já sem chunked, sem cabeçalhos)
typedef void (*http_body_cb)(const uint8_t *data, uint32_t len, void *ctx);

typedef struct {
    int         status;        // código HTTP da resposta final (200, 404...)
    int         used_https;    // 1 se a resposta final veio por TLS
    int         redirects;     // quantos redirecionamentos foram seguidos
    char        host[HTTP_HOST_MAX];   // host da resposta final
    uint16_t    port;          // porta da resposta final (0 = a padrao do esquema)
    char        path[HTTP_PATH_MAX];   // caminho da resposta final (com ?consulta)
    char        ctype[64];     // Content-Type da resposta final ("" se o servidor nao mandou)
    int         cancelled;     // 1 se o gancho de acompanhamento pediu pra parar
    const char *err;           // 0 se tudo certo; senão uma frase explicando o problema
} HttpResult;

// Busca uma URL com GET.
//   "https://exemplo.org/a"  -> só https
//   "http://exemplo.org/a"   -> só http
//   "exemplo.org/a"          -> tenta https primeiro; se não conectar, cai pra http
// Aceita host:porta, IP puro e segue redirecionamentos (até HTTP_MAX_REDIRECTS).
// Retorna 0 se chegou a receber uma resposta HTTP (mesmo 404/500 — veja res->status)
// e -1 se não conseguiu falar com o servidor (veja res->err).
//
// Só uma requisição por vez: os buffers são estáticos.
int http_fetch(const char *url, http_body_cb cb, void *ctx, HttpResult *res);

// ---- Acompanhamento opcional (usado pelo navegador) ----
// O gancho e chamado antes de cada etapa e a cada ~150 ms enquanto espera dados, e a cada
// pedaco do corpo. Se devolver != 0, o download para: res->cancelled = 1 (se ainda nao tinha
// resposta, http_fetch devolve -1; se ja estava no meio do corpo, devolve 0 e res->err avisa).
// "bytes" = quanto do corpo ja chegou.
#define HTTP_ST_DNS      1   // resolvendo o nome
#define HTTP_ST_CONNECT  2   // abrindo conexao (e o handshake seguro)
#define HTTP_ST_WAIT     3   // esperando a resposta
#define HTTP_ST_BODY     4   // recebendo o corpo
typedef int (*http_poll_fn)(int stage, const char *host, uint32_t bytes);
void http_set_poll(http_poll_fn fn);

// 0 = nao escreve nada no terminal de texto (necessario em modo grafico). Padrao: 1.
void http_set_verbose(int on);

#endif
