#include "http.h"
#include "dns.h"
#include "tcp.h"
#include "tls.h"
#include "idt.h"
#include "terminal.h"
#include <stdint.h>

// 1 = avisa no terminal quando cai pra http ou segue um redirecionamento
#define HTTP_VERBOSE 1

#define HOST_MAX   HTTP_HOST_MAX
#define PATH_MAX_  HTTP_PATH_MAX
#define LOC_MAX    512
#define HLINE_MAX  640      // maior linha de cabeçalho que guardamos (o excesso da linha é ignorado)
#define HEAD_TOTAL 32768    // limite do total de cabeçalhos, só pra não ler pra sempre

// Tempos de espera (ms)
#define T_DNS      5000
#define T_CONNECT  8000
#define T_TLS     15000
#define T_RECV     8000

typedef struct {
    int      https;               // 1 = https, 0 = http
    int      scheme_given;        // o usuário escreveu http:// ou https://?
    char     host[HOST_MAX];
    uint16_t port;                // 0 = porta padrão do esquema
    char     path[PATH_MAX_];
} Url;

// Buffers estáticos (uma requisição por vez)
static TcpConn g_tcp;
static TlsConn g_tls;
static char    g_line[HLINE_MAX];
static char    g_loc[LOC_MAX];
static uint8_t g_rx[1024];
static char    g_ctype[64];

// Acompanhamento (navegador) e mensagens no terminal
static http_poll_fn g_poll    = 0;
static int          g_verbose = 1;
static int          g_cancel  = 0;          // o gancho pediu pra parar
static int          g_stage   = HTTP_ST_DNS;
static uint32_t     g_bytes   = 0;
static const char  *g_host    = "";
void http_set_poll(http_poll_fn fn) { g_poll = fn; }
void http_set_verbose(int on)       { g_verbose = on; }

// Chama o gancho; devolve 1 se pediram pra parar
static int poll_hook(int stage) {
    g_stage = stage;
    if (g_poll && !g_cancel && g_poll(stage, g_host, g_bytes)) g_cancel = 1;
    return g_cancel;
}

// ---------------------------------------------------------------------
//  Utilidades de texto
// ---------------------------------------------------------------------

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static int starts_ci(const char *s, const char *prefix) {
    while (*prefix) {
        if (lower(*s) != lower(*prefix)) return 0;
        s++; prefix++;
    }
    return 1;
}

static void append(char *dst, int *n, int cap, const char *s) {
    while (*s && *n < cap - 1) dst[(*n)++] = *s++;
    dst[*n] = 0;
}

static void append_uint(char *dst, int *n, int cap, uint32_t v) {
    char t[12]; int k = 0;
    if (v == 0) t[k++] = '0';
    while (v) { t[k++] = (char)('0' + v % 10); v /= 10; }
    while (k) { char c[2] = { t[--k], 0 }; append(dst, n, cap, c); }
}

static int is_hex(char c) { return (c >= '0' && c <= '9') || (lower(c) >= 'a' && lower(c) <= 'f'); }
static int hex_val(char c) { return (c <= '9') ? c - '0' : lower(c) - 'a' + 10; }

// ---------------------------------------------------------------------
//  URL
// ---------------------------------------------------------------------

static int url_parse(const char *in, Url *u) {
    while (*in == ' ' || *in == '\t') in++;

    u->scheme_given = 1;
    if (starts_ci(in, "https://"))     { u->https = 1; in += 8; }
    else if (starts_ci(in, "http://")) { u->https = 0; in += 7; }
    else                               { u->https = 1; u->scheme_given = 0; }

    int n = 0;
    while (*in && *in != '/' && *in != ':' && *in != '?' && *in != '#' &&
           *in != ' ' && n < HOST_MAX - 1)
        u->host[n++] = *in++;
    u->host[n] = 0;
    if (n == 0) return -1;

    u->port = 0;
    if (*in == ':') {
        in++;
        uint32_t p = 0; int digits = 0;
        while (*in >= '0' && *in <= '9') { p = p * 10 + (uint32_t)(*in - '0'); in++; digits++; if (p > 65535) return -1; }
        if (digits == 0 || p == 0) return -1;
        u->port = (uint16_t)p;
    }

    int k = 0;
    if (*in == '/' ) {
        while (*in && *in != '#' && *in != ' ' && k < PATH_MAX_ - 1) u->path[k++] = *in++;
    } else if (*in == '?') {
        u->path[k++] = '/';
        while (*in && *in != '#' && *in != ' ' && k < PATH_MAX_ - 1) u->path[k++] = *in++;
    } else {
        u->path[k++] = '/';
    }
    if (*in && *in != '#' && *in != ' ') return -1;   // não coube (host ou caminho comprido demais)
    u->path[k] = 0;
    return 0;
}

static int parse_ipv4(const char *s, uint8_t ip[4]) {
    for (int i = 0; i < 4; i++) {
        if (*s < '0' || *s > '9') return 0;
        uint32_t v = 0;
        while (*s >= '0' && *s <= '9') { v = v * 10 + (uint32_t)(*s - '0'); s++; if (v > 255) return 0; }
        ip[i] = (uint8_t)v;
        if (i < 3) { if (*s != '.') return 0; s++; }
    }
    return *s == 0;
}

static int resolve_host(const char *host, uint8_t ip[4]) {
    if (parse_ipv4(host, ip)) return 1;
    return dns_resolve(host, ip, T_DNS);
}

// Descobre pra onde o Location aponta, a partir da URL atual
static int resolve_location(const Url *cur, int cur_https, const char *loc, Url *out) {
    static char tmp[LOC_MAX + 16];

    if (starts_ci(loc, "http://") || starts_ci(loc, "https://"))
        return url_parse(loc, out);

    if (loc[0] == '/' && loc[1] == '/') {           // //host/caminho (mesmo esquema)
        int n = 0;
        append(tmp, &n, sizeof(tmp), cur_https ? "https:" : "http:");
        append(tmp, &n, sizeof(tmp), loc);
        return url_parse(tmp, out);
    }

    // Mesmo servidor: copia host/porta/esquema e troca só o caminho
    *out = *cur;
    out->https = cur_https;
    out->scheme_given = 1;

    int k = 0;
    if (loc[0] == '/') {
        // caminho absoluto
    } else {
        // relativo: parte do diretório do caminho atual
        int last = 0;
        for (int i = 0; cur->path[i] && cur->path[i] != '?'; i++) if (cur->path[i] == '/') last = i;
        for (int i = 0; i <= last && k < PATH_MAX_ - 1; i++) out->path[k++] = cur->path[i];
    }
    while (*loc && *loc != '#' && k < PATH_MAX_ - 1) out->path[k++] = *loc++;
    if (*loc && *loc != '#') return -1;               // o caminho novo não coube
    out->path[k] = 0;
    return 0;
}

// ---------------------------------------------------------------------
//  Transporte (TCP puro ou TLS)
// ---------------------------------------------------------------------

static int conn_open(const uint8_t ip[4], const Url *u, int https, HttpResult *res) {
    uint16_t port = u->port ? u->port : (uint16_t)(https ? 443 : 80);
    if (poll_hook(HTTP_ST_CONNECT)) { res->err = "cancelado"; return 0; }
    if (!tcp_connect(&g_tcp, ip, port, T_CONNECT)) {
        res->err = "nao consegui conectar no servidor";
        return 0;
    }
    if (https) {
        if (!tls_connect(&g_tls, &g_tcp, u->host, T_TLS)) {
            res->err = g_tls.err ? g_tls.err : "o handshake seguro falhou";
            tcp_close(&g_tcp);
            return 0;
        }
    }
    return 1;
}

static int conn_write(int https, const uint8_t *d, uint32_t n) {
    if (https) return tls_send(&g_tls, d, n);
    while (n) {
        uint16_t k = (uint16_t)(n > 1400 ? 1400 : n);
        if (tcp_send(&g_tcp, d, k) < 0) return -1;
        d += k; n -= k;
    }
    return 0;
}

// >0 bytes, 0 = fechou, <0 = timeout
static int conn_read_once(int https, uint8_t *b, uint16_t max, uint32_t to) {
    return https ? tls_recv(&g_tls, b, max, to) : tcp_recv(&g_tcp, b, max, to);
}

// Com gancho ligado a espera e fatiada em 150 ms, pra poder cancelar (ESC no navegador).
// Um timeout so vale na primeira leitura do registro, entao fatiar e seguro tambem no TLS.
static int conn_read(int https, uint8_t *b, uint16_t max, uint32_t to) {
    if (!g_poll) return conn_read_once(https, b, max, to);
    uint32_t t0 = timer_get_ticks();
    for (;;) {
        uint32_t spent = timer_get_ticks() - t0;
        if (spent >= to) return -1;
        uint32_t left = to - spent;
        int r = conn_read_once(https, b, max, left < 150 ? left : 150);
        if (r >= 0) return r;
        if (https && g_tls.closed) return r;                       // erro de verdade, nao so espera
        if (poll_hook(g_stage)) return -1;                         // cancelado
    }
}

static void conn_close(int https) {
    if (https) tls_close(&g_tls);
    else       tcp_close(&g_tcp);
}

// ---------------------------------------------------------------------
//  Requisição e cabeçalhos
// ---------------------------------------------------------------------

static int send_request(const Url *u, int https) {
    static char req[HOST_MAX + PATH_MAX_ + 256];
    int n = 0, cap = sizeof(req);
    append(req, &n, cap, "GET ");
    append(req, &n, cap, u->path);
    append(req, &n, cap, " HTTP/1.1\r\nHost: ");
    append(req, &n, cap, u->host);
    uint16_t def = (uint16_t)(https ? 443 : 80);
    if (u->port && u->port != def) { append(req, &n, cap, ":"); append_uint(req, &n, cap, u->port); }
    append(req, &n, cap, "\r\nUser-Agent: Mozilla/5.0 (compatible; MyOS)\r\n"
                         "Accept: */*\r\n"
                         "Accept-Encoding: identity\r\n"      // sem gzip: a gente não descomprime
                         "Connection: close\r\n\r\n");
    return conn_write(https, (const uint8_t *)req, (uint32_t)n);
}

typedef struct {
    int      status;
    int      chunked;
    int      has_len;
    uint32_t content_len;
    int      has_loc;
} Head;

// Interpreta uma linha de cabeçalho (já sem o \r\n)
static void head_line(Head *h, int first, const char *line) {
    if (first) {                                        // "HTTP/1.1 200 OK"
        const char *p = line;
        while (*p && *p != ' ') p++;
        while (*p == ' ') p++;
        int st = 0;
        while (*p >= '0' && *p <= '9') { st = st * 10 + (*p - '0'); p++; }
        h->status = st;
        return;
    }

    const char *val = 0;
    int which = 0;
    if (starts_ci(line, "content-length:"))         { which = 1; val = line + 15; }
    else if (starts_ci(line, "transfer-encoding:")) { which = 2; val = line + 18; }
    else if (starts_ci(line, "location:"))          { which = 3; val = line + 9; }
    else if (starts_ci(line, "content-type:"))      { which = 4; val = line + 13; }
    if (!which) return;

    while (*val == ' ' || *val == '\t') val++;
    if (which == 1) {
        uint32_t v = 0;
        while (*val >= '0' && *val <= '9') { v = v * 10 + (uint32_t)(*val - '0'); val++; }
        h->has_len = 1; h->content_len = v;
    } else if (which == 2) {
        for (const char *p = val; *p; p++)
            if (starts_ci(p, "chunked")) { h->chunked = 1; break; }
    } else if (which == 4) {
        int k = 0;
        while (*val && *val != ';' && k < (int)sizeof(g_ctype) - 1) g_ctype[k++] = *val++;
        while (k > 0 && (g_ctype[k-1] == ' ' || g_ctype[k-1] == '\t')) k--;
        g_ctype[k] = 0;
    } else {
        int k = 0;
        while (*val && k < LOC_MAX - 1) g_loc[k++] = *val++;
        while (k > 0 && (g_loc[k-1] == ' ' || g_loc[k-1] == '\t')) k--;
        g_loc[k] = 0;
        h->has_loc = (k > 0);
    }
}

// Lê e interpreta os cabeçalhos byte a byte, guardando só a linha atual: não
// importa se o servidor mandou 300 bytes ou 20 KB de cookies. Quando acaba,
// *extra/*extra_len apontam pro começo do corpo que já veio junto (em g_rx).
static int read_head(int https, Head *h, const uint8_t **extra, uint32_t *extra_len,
                     HttpResult *res) {
    uint32_t llen = 0, total = 0;
    int first = 1;
    h->status = 0; h->chunked = 0; h->has_len = 0; h->content_len = 0; h->has_loc = 0;
    g_loc[0] = 0; g_ctype[0] = 0;

    for (;;) {
        int r = conn_read(https, g_rx, sizeof(g_rx), T_RECV);
        if (r == 0) { res->err = "o servidor desconectou antes de responder"; return -1; }
        if (r < 0)  { res->err = g_cancel ? "cancelado" : "tempo esgotado esperando a resposta do servidor"; return -1; }

        for (int i = 0; i < r; i++) {
            char c = (char)g_rx[i];
            if (c != '\n') {
                if (llen < HLINE_MAX - 1) g_line[llen++] = c;
                continue;
            }
            if (llen && g_line[llen - 1] == '\r') llen--;
            g_line[llen] = 0;

            if (llen == 0 && !first) {                  // linha vazia: acabaram os cabeçalhos
                *extra = g_rx + i + 1;
                *extra_len = (uint32_t)(r - i - 1);
                return 0;
            }
            head_line(h, first, g_line);
            if (first && (h->status < 100 || h->status > 599)) {
                res->err = "a resposta do servidor nao e HTTP valido";
                return -1;
            }
            first = 0;
            llen = 0;
        }
        total += (uint32_t)r;
        if (total > HEAD_TOTAL) { res->err = "os cabecalhos da resposta sao grandes demais"; return -1; }
    }
}

// ---------------------------------------------------------------------
//  Corpo da resposta (Content-Length, chunked ou até fechar)
// ---------------------------------------------------------------------

enum { M_UNTIL_CLOSE, M_LENGTH, M_CHUNKED };
enum { C_SIZE, C_EXT, C_SIZE_LF, C_DATA, C_DATA_CR, C_DATA_LF };

typedef struct {
    int      mode;
    uint32_t remaining;     // bytes que faltam (Content-Length ou do chunk atual)
    int      cstate;
    uint32_t csize;
    int      done;
} Body;

static void body_feed(Body *b, const uint8_t *d, uint32_t n, http_body_cb cb, void *ctx) {
    while (n && !b->done) {
        if (b->mode == M_UNTIL_CLOSE) {
            cb(d, n, ctx);
            return;
        }
        if (b->mode == M_LENGTH) {
            uint32_t k = n < b->remaining ? n : b->remaining;
            if (k) cb(d, k, ctx);
            b->remaining -= k;
            if (b->remaining == 0) b->done = 1;
            return;
        }

        // chunked
        switch (b->cstate) {
        case C_SIZE:
            if (is_hex((char)*d))      b->csize = (b->csize << 4) | (uint32_t)hex_val((char)*d);
            else if (*d == ';')        b->cstate = C_EXT;
            else if (*d == '\r')       b->cstate = C_SIZE_LF;
            d++; n--; break;
        case C_EXT:
            if (*d == '\r') b->cstate = C_SIZE_LF;
            d++; n--; break;
        case C_SIZE_LF:
            if (*d == '\n') {
                if (b->csize == 0) { b->done = 1; }      // último chunk; trailers a gente ignora
                else { b->remaining = b->csize; b->cstate = C_DATA; }
            }
            d++; n--; break;
        case C_DATA: {
            uint32_t k = n < b->remaining ? n : b->remaining;
            cb(d, k, ctx);
            d += k; n -= k; b->remaining -= k;
            if (b->remaining == 0) b->cstate = C_DATA_CR;
            break;
        }
        case C_DATA_CR:
            if (*d == '\r') b->cstate = C_DATA_LF;
            d++; n--; break;
        case C_DATA_LF:
            if (*d == '\n') { b->cstate = C_SIZE; b->csize = 0; }
            d++; n--; break;
        }
    }
}

// ---------------------------------------------------------------------
//  http_fetch
// ---------------------------------------------------------------------

static void say(const char *a, const char *b, const char *c) {
#if HTTP_VERBOSE
    if (!g_verbose) return;
    terminal_writestring(a);
    if (b) terminal_writestring(b);
    if (c) terminal_writestring(c);
    terminal_putchar('\n');
#else
    (void)a; (void)b; (void)c;
#endif
}

int http_fetch(const char *input, http_body_cb cb, void *ctx, HttpResult *res) {
    Url u;
    res->status = 0; res->used_https = 0; res->redirects = 0;
    res->host[0] = 0; res->path[0] = 0; res->err = 0;
    res->port = 0; res->ctype[0] = 0; res->cancelled = 0;
    g_cancel = 0; g_bytes = 0; g_host = "";

    if (url_parse(input, &u) < 0) { res->err = "endereco invalido ou longo demais"; return -1; }

    for (;;) {                                   // um giro por redirecionamento
        uint8_t ip[4];
        g_host = u.host; g_bytes = 0;
        if (poll_hook(HTTP_ST_DNS)) { res->err = "cancelado"; res->cancelled = 1; return -1; }
        if (!resolve_host(u.host, ip)) { res->err = "nao encontrei esse host (falha na consulta DNS)"; return -1; }

        // Sem esquema escrito: tenta https e depois http. Com esquema: só ele.
        int tries[2], ntries = 0;
        if (u.scheme_given) tries[ntries++] = u.https;
        else { tries[ntries++] = 1; tries[ntries++] = 0; }

        int https = 0, opened = 0;
        for (int t = 0; t < ntries && !opened; t++) {
            https = tries[t];
            opened = conn_open(ip, &u, https, res);
            if (!opened && t + 1 < ntries)
                say("[http] https nao funcionou (", res->err, "), tentando http puro...");
        }
        if (!opened) { res->cancelled = g_cancel; return -1; }
        res->err = 0;
        poll_hook(HTTP_ST_WAIT);

        Head h;
        const uint8_t *extra = 0;
        uint32_t extra_len = 0;
        if (send_request(&u, https) < 0) { res->err = "nao consegui enviar o pedido"; conn_close(https); return -1; }
        if (read_head(https, &h, &extra, &extra_len, res) < 0) { res->cancelled = g_cancel; conn_close(https); return -1; }

        // Redirecionamento?
        if ((h.status == 301 || h.status == 302 || h.status == 303 ||
             h.status == 307 || h.status == 308) && h.has_loc) {
            if (res->redirects >= HTTP_MAX_REDIRECTS) {
                res->err = "redirecionamentos demais";
                conn_close(https);
                return -1;
            }
            Url next;
            if (resolve_location(&u, https, g_loc, &next) < 0) {
                res->err = "o redirecionamento aponta para um endereco que nao entendi";
                conn_close(https);
                return -1;
            }
            conn_close(https);
            res->redirects++;
            say("[http] redirecionado para ", next.https ? "https://" : "http://", next.host);
            u = next;
            continue;
        }

        // Resposta final: entrega o corpo aos poucos
        res->status = h.status;
        res->used_https = https;
        res->port = u.port;
        for (int i = 0; i < (int)sizeof(res->ctype); i++) { res->ctype[i] = g_ctype[i]; if (!g_ctype[i]) break; }
        poll_hook(HTTP_ST_BODY);
        for (int i = 0; i < HOST_MAX; i++) { res->host[i] = u.host[i]; if (!u.host[i]) break; }
        for (int i = 0; i < PATH_MAX_; i++) { res->path[i] = u.path[i]; if (!u.path[i]) break; }

        Body b;
        b.cstate = C_SIZE; b.csize = 0; b.done = 0; b.remaining = 0;
        if (h.status == 204 || h.status == 304 || (h.status >= 100 && h.status < 200)) {
            b.mode = M_LENGTH; b.remaining = 0; b.done = 1;       // sem corpo
        } else if (h.chunked) {
            b.mode = M_CHUNKED;
        } else if (h.has_len) {
            b.mode = M_LENGTH; b.remaining = h.content_len;
            if (b.remaining == 0) b.done = 1;
        } else {
            b.mode = M_UNTIL_CLOSE;
        }

        if (extra_len) { g_bytes += extra_len; body_feed(&b, extra, extra_len, cb, ctx); }

        while (!b.done && !poll_hook(HTTP_ST_BODY)) {
            int r = conn_read(https, g_rx, sizeof(g_rx), T_RECV);
            if (g_cancel) break;
            if (r > 0) { g_bytes += (uint32_t)r; body_feed(&b, g_rx, (uint32_t)r, cb, ctx); continue; }
            if (r == 0) {
                if (b.mode != M_UNTIL_CLOSE) res->err = "a conexao fechou antes da pagina terminar";
                break;
            }
            res->err = "tempo esgotado no meio da pagina";
            break;
        }
        if (g_cancel) { res->cancelled = 1; res->err = "carregamento cancelado"; }
        conn_close(https);
        return 0;
    }
}
