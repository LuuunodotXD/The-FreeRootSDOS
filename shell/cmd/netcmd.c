// Comandos de rede do shell: ifconfig, arping, ping, wget e open.
#include "netcmd.h"
#include "net.h"
#include "arp.h"
#include "dns.h"
#include "icmp.h"
#include "netdev.h"
#include "terminal.h"
#include "http.h"
#include "dhcp.h"
#include <stdint.h>

// Quem grava o arquivo no disco e o seu shell. Tem dois jeitos de ligar:
//
//  1) net_set_save(drv_write): o wget baixa tudo pra um buffer de WGET_MAX bytes e
//     grava de uma vez. Simples, mas arquivo maior que o buffer e cortado.
//  2) net_set_save_stream(&fs): o wget grava aos poucos, conforme os dados chegam.
//     Nao tem limite de tamanho (so o espaco do disco) e nao usa o buffer.
//
// Se os dois estiverem ligados, vale o 2. Registrar por aqui evita que este arquivo
// precise enxergar o drv_write (que pode ser static).
static net_save_fn           save_fn   = 0;
static const net_stream_t   *fs_stream = 0;

void net_set_save(net_save_fn fn)               { save_fn = fn; }
void net_set_save_stream(const net_stream_t *fs) { fs_stream = fs; }

#ifndef WGET_MAX
#define WGET_MAX  1024    // so usado se o salvamento em partes (net_set_save_stream) nao estiver ligado; maior que isso e cortado (com aviso)
#endif
#define OPEN_MAX  16384   // quanto do corpo o "open" mostra na tela antes de cortar
#define URL_MAX   700     // maior endereco aceito na linha de comando

static uint8_t wget_buf[WGET_MAX];

// ---------------------------------------------------------------------
//  Utilidades
// ---------------------------------------------------------------------

static void put(const char *s) { terminal_writestring(s); }

static void put_uint(uint32_t v) {
    char t[11]; int n = 0;
    if (v == 0) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) terminal_putchar(t[--n]);
}

static void put_ip(const uint8_t ip[4]) {
    for (int i = 0; i < 4; i++) {
        put_uint(ip[i]);
        if (i < 3) terminal_putchar('.');
    }
}

static void put_mac(const uint8_t m[6]) {
    const char *h = "0123456789ABCDEF";
    for (int i = 0; i < 6; i++) {
        terminal_putchar(h[m[i] >> 4]);
        terminal_putchar(h[m[i] & 0xF]);
        if (i < 5) terminal_putchar(':');
    }
}

static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

// O comando é exatamente "name" (sem argumentos)? Ignora maiúsculas e espaços no fim.
static int is_cmd(const char *cmd, const char *name) {
    while (*name) { if (lc(*cmd) != *name) return 0; cmd++; name++; }
    while (*cmd == ' ') cmd++;
    return *cmd == 0;
}

// O comando é "name <algo>"? Devolve o <algo> ou 0. O nome tem que vir em minúsculas.
static const char *cmd_arg(const char *cmd, const char *name) {
    while (*name) { if (lc(*cmd) != *name) return 0; cmd++; name++; }
    if (*cmd != ' ') return 0;
    while (*cmd == ' ') cmd++;
    return *cmd ? cmd : 0;
}

// Copia o argumento tirando os espaços do fim. Retorna 0 se não coube ou ficou vazio.
static int copy_arg(char *dst, int cap, const char *src) {
    int n = 0;
    while (src[n]) {
        if (n >= cap - 1) return 0;
        dst[n] = src[n];
        n++;
    }
    while (n > 0 && dst[n - 1] == ' ') n--;
    dst[n] = 0;
    return n > 0;
}

// "a.b.c.d" com 4 números de 0 a 255 e mais nada. Nome de host começando com
// dígito (ex.: 3dnews.ru) não passa, e vai pro DNS como deve.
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

// ---------------------------------------------------------------------
//  wget: baixa e grava no sistema de arquivos (de uma vez ou aos poucos)
// ---------------------------------------------------------------------

static void put_int(int32_t v) {
    if (v < 0) { terminal_putchar('-'); put_uint((uint32_t)(-(v + 1)) + 1u); }
    else       put_uint((uint32_t)v);
}

// Letras, numeros, '-' e '_' passam do jeito que estao; o resto vira '_'.
static char dos_char(char c) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
        return c;
    return '_';
}

// Monta um nome 8.3 valido a partir do ultimo pedaco do caminho. Ex.: "glu-9.0.3.tar.gz"
// vira nome "glu-9_0_" e extensao "gz". So o ultimo ponto separa a extensao: ponto
// dentro do nome costuma ser recusado pelo sistema de arquivos.
static void make_dos_name(const char *path, char name[9], char ext[4]) {
    const char *base = path;
    for (int i = 0; path[i] && path[i] != '?' && path[i] != '#'; i++)
        if (path[i] == '/') base = path + i + 1;

    char tmp[64];
    int n = 0;
    while (base[n] && base[n] != '?' && base[n] != '#' && n < 63) { tmp[n] = base[n]; n++; }
    tmp[n] = 0;
    if (n == 0) {                                   // caminho terminado em "/": index.html
        const char *d = "index.html";
        for (n = 0; d[n]; n++) tmp[n] = d[n];
        tmp[n] = 0;
    }

    int dot = -1;
    for (int i = 0; i < n; i++) if (tmp[i] == '.') dot = i;

    int stem = (dot >= 0) ? dot : n;
    int ni = 0;
    for (int i = 0; i < stem && ni < 8; i++) name[ni++] = dos_char(tmp[i]);
    if (ni == 0) {                                  // ex.: ".algo": nao sobrou nome
        const char *d = "arquivo";
        for (; d[ni]; ni++) name[ni] = d[ni];
    }
    name[ni] = 0;

    int ei = 0;
    if (dot >= 0)
        for (int i = dot + 1; i < n && ei < 3; i++) ext[ei++] = dos_char(tmp[i]);
    ext[ei] = 0;
}

static void put_file(const char *name, const char *ext) {
    put(name);
    if (ext[0]) { terminal_putchar('.'); put(ext); }
}

// Estado do download enquanto os dados chegam
typedef struct {
    const HttpResult *res;      // o http_fetch preenche status e caminho antes do corpo comecar
    uint32_t total;             // modo buffer: bytes guardados
    int      truncated;         // modo buffer: o arquivo nao coube no buffer
    int      started;           // modo partes: begin() ja foi chamado
    int      failed;            // modo partes: begin() ou append() falhou
    int      code;              // codigo devolvido por quem falhou
    uint32_t written;           // modo partes: bytes ja gravados
    char     name[9], ext[4];   // nome 8.3 do arquivo
} WgetCtx;

static void wget_cb(const uint8_t *d, uint32_t n, void *vctx) {
    WgetCtx *c = (WgetCtx *)vctx;
    if (c->res->status < 200 || c->res->status > 299) return;   // pagina de erro: nao vale guardar

    if (!fs_stream) {                                  // modo buffer
        uint32_t room = WGET_MAX - c->total;
        if (n > room) { n = room; c->truncated = 1; }
        for (uint32_t i = 0; i < n; i++) wget_buf[c->total + i] = d[i];
        c->total += n;
        return;
    }

    if (c->failed) return;                             // modo partes: ja deu erro, so deixa passar
    if (!c->started) {
        make_dos_name(c->res->path, c->name, c->ext);
        int r = fs_stream->begin(c->name, c->ext);
        if (r < 0) { c->failed = 1; c->code = r; return; }
        c->started = 1;
    }
    int r = fs_stream->append((const char *)d, n);
    if (r < 0) { c->failed = 1; c->code = r; return; }
    c->written += n;
}

static void put_status(const HttpResult *res) {
    put("HTTP "); put_uint((uint32_t)res->status);
    put(res->used_https ? " (https" : " (http");
    if (res->redirects) {
        put(", "); put_uint((uint32_t)res->redirects);
        put(res->redirects == 1 ? " redirecionamento" : " redirecionamentos");
    }
    put(")\n");
}

static void do_wget(const char *url) {
    WgetCtx c;
    HttpResult res;

    if (!fs_stream && !save_fn) {
        put("O salvamento de arquivos ainda nao foi configurado (chame net_set_save ou net_set_save_stream ao iniciar o shell).\n");
        return;
    }

    c.res = &res; c.total = 0; c.truncated = 0; c.started = 0; c.failed = 0;
    c.code = 0; c.written = 0; c.name[0] = 0; c.ext[0] = 0;

    put("Baixando "); put(url); put("...\n");
    if (http_fetch(url, wget_cb, &c, &res) < 0) {
        if (c.started) {                               // conexao caiu no meio: nao deixa arquivo pela metade
            if (fs_stream->abort) fs_stream->abort(); else fs_stream->end();
        }
        put("Nao consegui baixar: "); put(res.err); put("\n");
        return;
    }
    put_status(&res);

    if (fs_stream && c.started) {                      // fecha mesmo se deu erro no meio
        int e = fs_stream->end();
        if (e < 0 && !c.failed) { c.failed = 1; c.code = e; }
    }

    if (res.status < 200 || res.status > 299) { put("O servidor nao entregou o arquivo, entao nada foi salvo.\n"); return; }

    if (fs_stream) {
        if (!c.started && !c.failed) { put("A resposta veio vazia, entao nada foi salvo.\n"); return; }
        if (res.err) { put("Aviso: "); put(res.err); put(".\n"); }
        if (c.failed) {
            if (!c.started) {
                put("Nao consegui criar o arquivo "); put_file(c.name, c.ext);
                put(" (codigo "); put_int(c.code); put(").\n");
            } else {
                put("Falha ao gravar o arquivo "); put_file(c.name, c.ext);
                put(" apos "); put_uint(c.written); put(" bytes (codigo "); put_int(c.code);
                put("): nada foi gravado.\n");
            }
            return;
        }
        put("Salvo: "); put_file(c.name, c.ext);
        put(" ("); put_uint(c.written); put(" bytes)\n");
        return;
    }

    // Modo buffer: grava de uma vez
    if (c.total == 0) { put("A resposta veio vazia, entao nada foi salvo.\n"); return; }
    if (res.err) { put("Aviso: "); put(res.err); put(".\n"); }
    if (c.truncated) {
        put("Aviso: o arquivo e maior que "); put_uint(WGET_MAX);
        put(" bytes, entao so a primeira parte foi guardada.\n");
    }
    make_dos_name(res.path, c.name, c.ext);
    int r = save_fn(c.name, c.ext, (const char *)wget_buf, c.total);
    if (r >= 0) {
        put("Salvo: "); put_file(c.name, c.ext);
        put(" ("); put_uint(c.total); put(" bytes)\n");
    } else {
        put("Nao consegui salvar o arquivo "); put_file(c.name, c.ext);
        put(" ("); put_uint(c.total); put(" bytes, codigo "); put_int(r); put(").\n");
    }
}

// ---------------------------------------------------------------------
//  open: mostra o corpo da página na tela (texto puro, sem renderizar)
// ---------------------------------------------------------------------

typedef struct { uint32_t shown; int cut; } View;

static void view_cb(const uint8_t *d, uint32_t n, void *ctx) {
    View *v = (View *)ctx;
    for (uint32_t i = 0; i < n; i++) {
        if (v->shown >= OPEN_MAX) { v->cut = 1; return; }
        uint8_t b = d[i];
        v->shown++;
        if (b == '\n' || (b >= 32 && b < 127)) terminal_putchar((char)b);
        else if (b == '\t')                    terminal_putchar(' ');
        else if (b != '\r')                    terminal_putchar('?');
    }
}

static void do_open(const char *url) {
    View v = { 0, 0 };
    HttpResult res;

    put("Abrindo "); put(url); put("...\n");
    if (http_fetch(url, view_cb, &v, &res) < 0) {
        put("Nao consegui abrir: "); put(res.err); put("\n");
        return;
    }
    put("\n--- ");
    put_status(&res);
    if (v.cut) { put("(saida cortada apos "); put_uint(OPEN_MAX); put(" bytes)\n"); }
    if (res.err) { put("Aviso: "); put(res.err); put(".\n"); }
}

// ---------------------------------------------------------------------
//  Despachante
// ---------------------------------------------------------------------

int net_shell_command(const char *cmd) {
    const char *a;
    char arg[URL_MAX];

    if (is_cmd(cmd, "ifconfig")) {
        if (!netdev_present()) { put("Nenhuma placa de rede encontrada.\n"); return 1; }
        uint8_t m[6];
        netdev_get_mac(m);
        put("eth0  Driver:  "); put(netdev_driver_name()); put("\n");
        put("      MAC:     "); put_mac(m);                  put("\n");
        put("      IP:      "); put_ip(net_ip);              put("\n");
        put("      Mascara: "); put_ip(net_mask);            put("\n");
        put("      Gateway: "); put_ip(net_gw);              put("\n");
        for (int i = 0; i < dns_server_count(); i++) {
            put(i == 0 ? "      DNS:     " : "               ");
            put_ip(dns_server(i)); put("\n");
        }
        if (dhcp_bound()) {
            put("      Origem:  DHCP ("); put_ip(dhcp_server_ip()); put(")\n");
        } else {
            put("      Origem:  configuracao fixa\n");
        }
        return 1;
    }

    if (is_cmd(cmd, "dhcp")) {
        if (!netdev_present()) { put("Nenhuma placa de rede encontrada.\n"); return 1; }
        put("Pedindo um endereco ao servidor DHCP...\n");
        if (dhcp_run(8000)) {
            put("Pronto! IP "); put_ip(net_ip);
            put(", gateway "); put_ip(net_gw); put("\n");
        } else {
            put("Ninguem respondeu. Continua valendo a configuracao anterior.\n");
        }
        return 1;
    }

    if ((a = cmd_arg(cmd, "arping"))) {
        uint8_t ip[4], mac[6];
        if (!copy_arg(arg, sizeof(arg), a) || !parse_ipv4(arg, ip)) {
            put("Uso: arping a.b.c.d\n");
            return 1;
        }
        put("Resolvendo... ");
        if (arp_resolve(ip, mac, 2000)) { put_mac(mac); put("\n"); }
        else                            put("Tempo esgotado.\n");
        return 1;
    }

    if ((a = cmd_arg(cmd, "ping"))) {
        uint8_t ip[4];
        if (!copy_arg(arg, 128, a)) { put("Uso: ping <nome ou a.b.c.d>\n"); return 1; }
        if (!parse_ipv4(arg, ip)) {
            put("Resolvendo "); put(arg); put("...\n");
            if (!dns_resolve(arg, ip, 3000)) { put("Falha na consulta DNS.\n"); return 1; }
        }
        put("PING "); put_ip(ip); put("\n");
        for (uint16_t seq = 0; seq < 4; seq++) {
            int rtt = icmp_ping(ip, seq, 2000);
            put("seq="); put_uint(seq);
            if (rtt >= 0) { put(" tempo="); put_uint((uint32_t)rtt); put("ms\n"); }
            else          put(" tempo esgotado\n");
        }
        return 1;
    }

    if ((a = cmd_arg(cmd, "wget"))) {
        if (!copy_arg(arg, sizeof(arg), a)) { put("Esse endereco e longo demais.\n"); return 1; }
        do_wget(arg);
        return 1;
    }

    if ((a = cmd_arg(cmd, "open"))) {
        if (!copy_arg(arg, sizeof(arg), a)) { put("Esse endereco e longo demais.\n"); return 1; }
        do_open(arg);
        return 1;
    }

    return 0;
}
