// pipecmd.c - pipes e redirecionamento de saida do shell.
// Como funciona: a saida de cada comando e capturada (terminal_set_capture) num buffer na RAM;
// ele vira a entrada do proximo comando, ou e gravado no arquivo do ">" / ">>".
#include <stdint.h>
#include "pipecmd.h"
#include "terminal.h"
#include "vfs.h"
#include "kmalloc.h"

#define MAX_STAGES   8
#define CAP_LIMIT    (512u * 1024u)       // maximo que um estagio pode produzir

static const uint8_t *g_in = 0;           // entrada do comando que esta rodando
static uint32_t       g_in_len = 0;

static uint8_t *cap_buf = 0;
static uint32_t cap_len = 0, cap_cap = 0;
static int      cap_overflow = 0;

const uint8_t *pipe_stdin(uint32_t *len) {
    if (!g_in) return 0;
    if (len) *len = g_in_len;
    return g_in;
}
int pipe_stdout_captured(void) { return terminal_capturing(); }

// ---- captura ---------------------------------------------------------------------------
static void cap_char(char c) {
    if (cap_overflow) return;
    if (cap_len + 2 > cap_cap) {                       // +1 pro '\0' final
        uint32_t nc = cap_cap ? cap_cap * 2 : 2048;
        if (nc > CAP_LIMIT + 2) nc = CAP_LIMIT + 2;
        if (cap_len + 2 > nc) { cap_overflow = 1; return; }
        uint8_t *nb = (uint8_t *)kmalloc(nc);
        if (!nb) { cap_overflow = 1; return; }
        for (uint32_t i = 0; i < cap_len; i++) nb[i] = cap_buf[i];
        if (cap_buf) kfree(cap_buf);
        cap_buf = nb; cap_cap = nc;
    }
    cap_buf[cap_len++] = (uint8_t)c;
}

static void cap_begin(void) {
    cap_buf = 0; cap_len = cap_cap = 0; cap_overflow = 0;
    terminal_set_capture(cap_char);
}
// Termina a captura; devolve o buffer (com '\0' no fim) que passa a ser de quem chamou.
static uint8_t *cap_end(uint32_t *len) {
    terminal_set_capture(0);
    if (!cap_buf) {                                    // nada foi escrito
        cap_buf = (uint8_t *)kmalloc(2);
        cap_cap = 2;
    }
    if (cap_buf) cap_buf[cap_len] = 0;
    *len = cap_len;
    uint8_t *b = cap_buf;
    cap_buf = 0;
    return b;
}

// ---- leitura da linha --------------------------------------------------------------------
static int is_sp(char c) { return c == ' ' || c == '\t'; }

static int first_word_is(const char *s, const char *w) {
    while (is_sp(*s)) s++;
    while (*w) { char c = *s++; if (c >= 'A' && c <= 'Z') c += 32; if (c != *w++) return 0; }
    return *s == 0 || is_sp(*s);
}

// Corta em estagios. Devolve quantos; redir = 0 / 1 (>) / 2 (>>) e rfile = arquivo (no fim da linha).
static int split_line(char *buf, char *stage[], int *redir, char **rfile) {
    int n = 0, inq = 0;
    *redir = 0; *rfile = 0;
    stage[n++] = buf;
    for (char *p = buf; *p; p++) {
        if (*p == '"') { inq = !inq; continue; }
        if (inq) continue;
        int sp_before = (p == buf) || is_sp(p[-1]);
        if (!sp_before) continue;
        if (*p == '|' && is_sp(p[1])) {
            if (n >= MAX_STAGES) return -1;
            *p = 0; stage[n++] = p + 1; p++;
        } else if (*p == '>') {
            int app = (p[1] == '>');
            char *after = p + 1 + app;
            if (!is_sp(*after)) continue;
            *p = 0;
            while (is_sp(*after)) after++;
            if (!*after) return -2;                    // faltou o nome do arquivo
            *redir = app ? 2 : 1; *rfile = after;
            char *e = after; while (*e) e++;
            while (e > after && is_sp(e[-1])) *--e = 0;
            break;
        }
    }
    return n;
}

static char *trim(char *s) {
    while (is_sp(*s)) s++;
    char *e = s; while (*e) e++;
    while (e > s && is_sp(e[-1])) *--e = 0;
    return s;
}

// ---- execucao ------------------------------------------------------------------------------
static int save_output(const char *file, int append, const uint8_t *data, uint32_t len) {
    if (!append) return vfs_save(file, data, len);
    const uint8_t *cur = 0; uint32_t cl = 0; void *rel = 0;
    int rc = vfs_load(file, &cur, &cl, &rel);
    if (rc == VFS_ENOENT) { cur = 0; cl = 0; rel = 0; }
    else if (rc < 0) return rc;
    uint8_t *all = (uint8_t *)kmalloc(cl + len + 1);
    if (!all) { vfs_release(rel); return VFS_ENOMEM; }
    for (uint32_t i = 0; i < cl; i++) all[i] = cur[i];
    for (uint32_t i = 0; i < len; i++) all[cl + i] = data[i];
    vfs_release(rel);
    rc = vfs_save(file, all, cl + len);
    kfree(all);
    return rc;
}

int pipeline_run(const char *line, int (*exec)(const char *cmd)) {
    // So vale a pena olhar a linha se tem ' | ' ou ' > ' nela
    int has = 0;
    for (const char *p = line; *p; p++) if ((*p == '|' || *p == '>') && (p == line || is_sp(p[-1]))) { has = 1; break; }
    if (!has) return 0;
    if (first_word_is(line, "write") || first_word_is(line, "append")) return 0;

    char buf[512];
    int i = 0;
    while (line[i] && i < 511) { buf[i] = line[i]; i++; }
    buf[i] = 0;

    char *stage[MAX_STAGES], *rfile;
    int redir, n = split_line(buf, stage, &redir, &rfile);
    if (n == -1) { terminal_writestring("pipe: comandos demais na mesma linha\n"); return 1; }
    if (n == -2) { terminal_writestring("Uso: comando > arquivo   (ou >> pra acrescentar)\n"); return 1; }
    if (n == 1 && !redir) return 0;                    // era so um '|' ou '>' solto no meio do texto

    uint8_t *in = 0; uint32_t in_len = 0;
    for (int k = 0; k < n; k++) {
        char *cmd = trim(stage[k]);
        if (!*cmd) { terminal_writestring("pipe: comando vazio\n"); if (in) kfree(in); return 1; }
        int last = (k == n - 1);
        int capture = !last || redir;
        g_in = in; g_in_len = in_len;
        if (capture) cap_begin();
        exec(cmd);
        uint8_t *out = 0; uint32_t out_len = 0; int overflow = 0;
        if (capture) { overflow = cap_overflow; out = cap_end(&out_len); }
        g_in = 0; g_in_len = 0;
        if (in) kfree(in);
        in = out; in_len = out_len;
        if (overflow) {
            terminal_writestring("pipe: a saida passou de 512 KB, cortei\n");
        }
        if (capture && !in) { terminal_writestring("pipe: sem memoria\n"); return 1; }
    }
    if (redir && in) {
        int rc = save_output(rfile, redir == 2, in, in_len);
        if (rc < 0) { terminal_writestring(">: "); terminal_writestring(vfs_strerror(rc)); terminal_putchar('\n'); }
        kfree(in);
    }
    return 1;
}

// ---- entrada dos filtros ---------------------------------------------------------------------
int sh_in_open(const char *who, const char *path, sh_in_t *in) {
    in->d = 0; in->n = 0; in->rel = 0;
    if (path && path[0]) {
        int rc = vfs_load(path, &in->d, &in->n, &in->rel);
        if (rc < 0) {
            terminal_writestring(who); terminal_writestring(": "); terminal_writestring(path);
            terminal_writestring(": "); terminal_writestring(vfs_strerror(rc)); terminal_putchar('\n');
            return -1;
        }
        return 0;
    }
    uint32_t len;
    const uint8_t *p = pipe_stdin(&len);
    if (!p) {
        terminal_writestring(who); terminal_writestring(": passe um arquivo ou use um pipe (ex.: cat a.txt | ");
        terminal_writestring(who); terminal_writestring(")\n");
        return -1;
    }
    in->d = p; in->n = len;
    return 0;
}

void sh_in_close(sh_in_t *in) {
    if (in->rel) vfs_release(in->rel);
    in->d = 0; in->n = 0; in->rel = 0;
}
