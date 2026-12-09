// script.c -- motor dos scripts .cha (rotulos, goto, if, argumentos, comentarios)
#include <stdint.h>
#include "script.h"
#include "terminal.h"
#include "keyboard.h"
#include "vfs.h"
#include "env.h"

#define LINE_MAX     512
#define MAX_ARGS     9
#define MAX_DEPTH    8        // script chamando script chamando script...
#define MAX_JUMPS    20000    // um goto em laco infinito acaba parando

static int depth;

// ---------------------------------------------------------------- texto
static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int ieq(const char *a, const char *b) {
    while (*a && *b) { if (lower((unsigned char)*a) != lower((unsigned char)*b)) return 0; a++; b++; }
    return *a == *b;
}
static int len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static const char *skip_sp(const char *s) { while (*s == ' ' || *s == '\t') s++; return s; }
static int is_sp(char c) { return c == ' ' || c == '\t'; }

// Le uma palavra de 's' para 'out' (aceita "entre aspas"); devolve o que sobrou depois dela.
static const char *token(const char *s, char *out, int n) {
    s = skip_sp(s);
    int i = 0;
    if (*s == '"') {
        s++;
        while (*s && *s != '"') { if (i < n - 1) out[i++] = *s; s++; }
        if (*s == '"') s++;
    } else {
        while (*s && !is_sp(*s)) { if (i < n - 1) out[i++] = *s; s++; }
    }
    out[i] = 0;
    return s;
}

// ---------------------------------------------------------------- estado de uma execucao
typedef struct {
    char  buf[256];                 // copia dos argumentos, cortada em palavras
    char *arg[MAX_ARGS + 1];        // arg[0] nao usado; arg[1..n]
    int   n;                        // quantos argumentos ainda restam
    const char *text;               // script inteiro
    void (*exec)(char *);
    int   jumps;
    int   stop;                     // 1 = terminou (exit, erro ou Esc)
    const char *jump_to;            // preenchido por goto: onde continuar
} Run;

static void args_split(Run *r, const char *args) {
    int i = 0;
    args = skip_sp(args);
    while (*args && i < (int)sizeof r->buf - 1) r->buf[i++] = *args++;
    r->buf[i] = 0;
    r->n = 0;
    char *p = r->buf;
    while (*p && r->n < MAX_ARGS) {
        while (is_sp(*p)) *p++ = 0;
        if (!*p) break;
        r->arg[++r->n] = p;
        while (*p && !is_sp(*p)) p++;
    }
}

static void args_shift(Run *r) {
    if (r->n == 0) return;
    for (int i = 1; i < r->n; i++) r->arg[i] = r->arg[i + 1];
    r->n--;
}

// Troca %1..%9, %* e %% pelos argumentos
static void expand_args(Run *r, const char *src, char *dst, int cap) {
    int o = 0;
    while (*src && o < cap - 1) {
        if (*src == '%' && src[1] >= '1' && src[1] <= '9') {
            int k = src[1] - '0';
            if (k <= r->n) for (const char *a = r->arg[k]; *a && o < cap - 1; a++) dst[o++] = *a;
            src += 2;
        } else if (*src == '%' && src[1] == '*') {
            for (int k = 1; k <= r->n; k++) {
                if (k > 1 && o < cap - 1) dst[o++] = ' ';
                for (const char *a = r->arg[k]; *a && o < cap - 1; a++) dst[o++] = *a;
            }
            src += 2;
        } else if (*src == '%' && src[1] == '%') {
            dst[o++] = '%'; src += 2;
        } else {
            dst[o++] = *src++;
        }
    }
    dst[o] = 0;
}

// ---------------------------------------------------------------- rotulos
// Acha a linha ":nome" e devolve o ponteiro para a linha seguinte (0 se nao existe)
static const char *find_label(const char *text, const char *name) {
    const char *p = text;
    while (*p) {
        const char *ls = p;
        while (*p && *p != '\n') p++;
        const char *le = p;
        if (*p == '\n') p++;
        ls = skip_sp(ls);
        if (*ls == ':' && ls[1] != ':') {
            char lab[48]; int i = 0;
            ls++;
            while (ls < le && !is_sp(*ls) && *ls != '\r' && i < (int)sizeof lab - 1) lab[i++] = *ls++;
            lab[i] = 0;
            if (ieq(lab, name)) return p;
        }
    }
    return 0;
}

// ---------------------------------------------------------------- uma instrucao
static void run_line(Run *r, const char *line);

// if [not] exist <caminho> <cmd>   |   if [not] <a> == <b> <cmd>
static void do_if(Run *r, const char *rest) {
    char a[128], b[128], w[128];
    int neg = 0, cond = 0;
    rest = token(rest, a, sizeof a);
    if (ieq(a, "not")) { neg = 1; rest = token(rest, a, sizeof a); }
    if (ieq(a, "exist")) {
        rest = token(rest, w, sizeof w);
        vfs_ent_t e;
        cond = w[0] && vfs_stat(w, &e) == 0;
    } else {
        rest = token(rest, w, sizeof w);                  // deve ser "=="
        if (!(w[0] == '=' && w[1] == '=' && !w[2])) {
            terminal_writestring("script: use  if [not] exist <arq> <cmd>  ou  if [not] <a> == <b> <cmd>\n");
            r->stop = 1;
            return;
        }
        rest = token(rest, b, sizeof b);
        cond = ieq(a, b);
    }
    if (neg) cond = !cond;
    rest = skip_sp(rest);
    if (cond && *rest) run_line(r, rest);
}

// Roda um comando; trata as instrucoes do proprio script e entrega o resto para a shell
static void run_line(Run *r, const char *line) {
    char first[32];
    const char *rest = token(line, first, sizeof first);
    if (!first[0]) return;

    if (first[0] == '#' || (first[0] == ':' && first[1] == ':') || ieq(first, "rem")) return;
    if (first[0] == ':') return;                          // rotulo: so marca lugar

    if (ieq(first, "return")) { r->stop = 1; return; }       // "exit" continua sendo o comando da shell (fecha o terminal)
    if (ieq(first, "shift")) { args_shift(r); return; }
    if (ieq(first, "pause")) {
        terminal_writestring("Pressione uma tecla para continuar...");
        int k = getchar();
        terminal_putchar('\n');
        if (k == KEY_ESC) r->stop = 1;
        return;
    }
    if (ieq(first, "goto")) {
        char name[48];
        token(rest, name, sizeof name);
        const char *nm = name[0] == ':' ? name + 1 : name;
        const char *to = find_label(r->text, nm);
        if (!to) {
            terminal_writestring("script: rotulo nao encontrado: ");
            terminal_writestring(nm);
            terminal_putchar('\n');
            r->stop = 1;
            return;
        }
        if (++r->jumps > MAX_JUMPS) {
            terminal_writestring("script: muitos saltos, parei (laco infinito?). \n");
            r->stop = 1;
            return;
        }
        r->jump_to = to;
        return;
    }
    if (ieq(first, "if")) {
        char ex[LINE_MAX];
        env_expand(rest, ex, sizeof ex);                  // $VAR ja vale dentro da condicao
        do_if(r, ex);
        return;
    }

    char tmp[LINE_MAX];                                   // a shell recebe uma copia que ela pode alterar
    int i = 0;
    while (line[i] && i < LINE_MAX - 1) { tmp[i] = line[i]; i++; }
    tmp[i] = 0;
    r->exec(tmp);
}

// ---------------------------------------------------------------- execucao
void script_run(const char *text, const char *args, void (*exec)(char *line)) {
    if (depth >= MAX_DEPTH) {
        terminal_writestring("script: scripts chamando scripts demais\n");
        return;
    }
    depth++;

    Run r;
    r.text = text; r.exec = exec; r.jumps = 0; r.stop = 0; r.jump_to = 0;
    args_split(&r, args ? args : "");

    const char *p = text;
    while (*p && !r.stop) {
        char raw[LINE_MAX];
        int i = 0;
        while (*p && *p != '\n') { if (i < LINE_MAX - 1) raw[i++] = *p; p++; }
        if (*p == '\n') p++;
        raw[i] = 0;
        while (i > 0 && (raw[i - 1] == '\r' || is_sp(raw[i - 1]))) raw[--i] = 0;   // arquivos do Windows terminam em \r\n

        if (getchar_nonblock() == KEY_ESC) {
            terminal_writestring("script: interrompido (Esc)\n");
            break;
        }

        const char *l = skip_sp(raw);
        if (!*l) continue;

        char line[LINE_MAX];
        expand_args(&r, l, line, sizeof line);
        run_line(&r, line);
        if (r.jump_to) { p = r.jump_to; r.jump_to = 0; }
    }
    depth--;
}
