// textcmd.c - comandos de texto do shell: more, grep, head, tail, wc, sort, uniq, cmp, diff,
// echo e touch. Todos leem de arquivo ou do pipe ("cat a.txt | grep oi").
#include <stdint.h>
#include "textcmd.h"
#include "pipecmd.h"
#include "filecmd.h"
#include "terminal.h"
#include "keyboard.h"
#include "vfs.h"
#include "kmalloc.h"

#define SCREEN_COLS 80
#define MAX_LINES   8192

static const char *next_word(const char *s, char *out, int n) {
    while (*s == ' ') s++;
    int i = 0;
    while (*s && *s != ' ') { if (i < n - 1) out[i++] = *s; s++; }
    out[i] = 0;
    while (*s == ' ') s++;
    return s;
}
static const char *word_after(const char *cmd, const char *p) {
    while (*p) { char c = *cmd++; if (c >= 'A' && c <= 'Z') c += 32; if (c != *p++) return 0; }
    if (*cmd && *cmd != ' ') return 0;
    while (*cmd == ' ') cmd++;
    return cmd;
}
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void say(const char *s) { terminal_writestring(s); }
static void say_num(uint32_t v) {
    char b[12]; int i = 11; b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    terminal_writestring(b + i);
}
static char lower(char c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }

typedef struct { const uint8_t *p; uint32_t n; } line_t;

// Corta o texto em linhas (sem o '\n'). Devolve quantas; *out e alocado (kfree). -1 = sem memoria / demais.
static int split_lines(const uint8_t *d, uint32_t n, line_t **out) {
    uint32_t cnt = 0;
    for (uint32_t i = 0; i < n; i++) if (d[i] == '\n') cnt++;
    if (n && d[n - 1] != '\n') cnt++;
    if (cnt > MAX_LINES) return -2;
    line_t *l = (line_t *)kmalloc((cnt ? cnt : 1) * sizeof(line_t));
    if (!l) return -1;
    uint32_t k = 0, s = 0;
    for (uint32_t i = 0; i < n; i++)
        if (d[i] == '\n') {
            uint32_t e = i; if (e > s && d[e - 1] == '\r') e--;
            l[k].p = d + s; l[k].n = e - s; k++; s = i + 1;
        }
    if (s < n) { uint32_t e = n; if (e > s && d[e - 1] == '\r') e--; l[k].p = d + s; l[k].n = e - s; k++; }
    *out = l;
    return (int)k;
}
static void split_err(const char *who, int rc) {
    say(who); say(rc == -2 ? ": texto com linhas demais (limite 8192)\n" : ": sem memoria\n");
}

static void put_line(const line_t *l) {
    for (uint32_t i = 0; i < l->n; i++) { char c = (char)l->p[i]; terminal_putchar(c ? c : '.'); }
    terminal_putchar('\n');
}

// Le "-n N" ou "-N" e devolve o resto dos argumentos
static const char *num_opt(const char *arg, int *val) {
    char tok[128];
    for (;;) {
        const char *rest = next_word(arg, tok, sizeof tok);
        if (tok[0] == '-' && tok[1] == 'n' && !tok[2]) {
            char num[16]; rest = next_word(rest, num, sizeof num);
            int v = 0; for (int i = 0; is_digit(num[i]); i++) v = v * 10 + (num[i] - '0');
            if (v > 0) *val = v;
            arg = rest;
        } else if (tok[0] == '-' && is_digit(tok[1])) {
            int v = 0; for (int i = 1; is_digit(tok[i]); i++) v = v * 10 + (tok[i] - '0');
            if (v > 0) *val = v;
            arg = rest;
        } else return arg;
    }
}

// ---- more --------------------------------------------------------------------------------------
static void do_more(const char *arg) {
    int rows = 23;
    arg = num_opt(arg, &rows);
    char path[128]; next_word(arg, path, sizeof path);
    sh_in_t in;
    if (sh_in_open("more", path, &in) < 0) return;
    int paged = !pipe_stdout_captured();
    int lines = 0, col = 0, quit = 0;
    for (uint32_t i = 0; i < in.n && !quit; i++) {
        char c = (char)in.d[i];
        if (c == '\r') continue;
        if (!c) c = '.';
        terminal_putchar(c);
        if (c == '\n') { lines++; col = 0; }
        else if (c == '\t') col = (col + 8) & ~7;
        else col++;
        if (col >= SCREEN_COLS) { lines++; col = 0; }
        if (paged && col == 0 && lines >= rows && i + 1 < in.n) {
            say("-- mais -- (espaco: pagina, enter: linha, q: sair)");
            int k = getchar();
            say("\r                                                  \r");
            if (k == 'q' || k == 'Q' || k == KEY_ESC) quit = 1;
            else if (k == '\n' || k == '\r') lines = rows - 1;
            else lines = 0;
        }
    }
    if (col) terminal_putchar('\n');
    sh_in_close(&in);
}

// ---- grep ----------------------------------------------------------------------------------------
// Casador de expressoes simples (Kernighan & Pike): . * ^ $ e \ para escapar
static int match_here(const char *re, const char *t);
static int match_star(int c, const char *re, const char *t) {
    do { if (match_here(re, t)) return 1; } while (*t && (*t++ == c || c == '.'));
    return 0;
}
static int match_here(const char *re, const char *t) {
    if (!re[0]) return 1;
    if (re[0] == '\\' && re[1]) {
        if (re[2] == '*') return match_star(re[1], re + 3, t);
        return *t == re[1] && match_here(re + 2, t + 1);
    }
    if (re[1] == '*') return match_star(re[0], re + 2, t);
    if (re[0] == '$' && !re[1]) return *t == 0;
    if (*t && (re[0] == '.' || re[0] == *t)) return match_here(re + 1, t + 1);
    return 0;
}
static int match_re(const char *re, const char *t) {
    if (re[0] == '^') return match_here(re + 1, t);
    do { if (match_here(re, t)) return 1; } while (*t++);
    return 0;
}

typedef struct {
    char pat[128];
    int icase, number, invert, count_only, list_only, with_name;
    uint32_t total;
} grep_t;

// Procura em um bloco de texto. Devolve quantas linhas casaram.
static uint32_t grep_text(grep_t *g, const char *name, const uint8_t *d, uint32_t n) {
    line_t *ls; int cnt = split_lines(d, n, &ls);
    if (cnt < 0) { split_err("grep", cnt); return 0; }
    uint32_t hits = 0;
    char buf[512];
    for (int i = 0; i < cnt; i++) {
        uint32_t len = ls[i].n < 511 ? ls[i].n : 511;
        for (uint32_t k = 0; k < len; k++) { char c = (char)ls[i].p[k]; buf[k] = g->icase ? lower(c) : c; }
        buf[len] = 0;
        int m = match_re(g->pat, buf);
        if (m == g->invert) continue;
        hits++;
        if (g->count_only || g->list_only) { if (g->list_only) break; continue; }
        if (g->with_name) { say(name); say(":"); }
        if (g->number) { say_num((uint32_t)i + 1); say(":"); }
        put_line(&ls[i]);
    }
    kfree(ls);
    return hits;
}

static int grep_file(const char *path, const vfs_ent_t *e, void *ud) {
    grep_t *g = (grep_t *)ud;
    if (e && e->is_dir) return 0;
    sh_in_t in;
    if (sh_in_open("grep", path, &in) < 0) return 0;
    uint32_t h = grep_text(g, path, in.d, in.n);
    if (g->list_only && h) { say(path); terminal_putchar('\n'); }
    if (g->count_only) { if (g->with_name) { say(path); say(":"); } say_num(h); terminal_putchar('\n'); }
    g->total += h;
    sh_in_close(&in);
    return 0;
}

static void do_grep(const char *arg) {
    grep_t g; g.icase = g.number = g.invert = g.count_only = g.list_only = g.with_name = 0; g.total = 0; g.pat[0] = 0;
    int recurse = 0, have_pat = 0, nfiles = 0;
    char tok[128], files[8][128];
    while (*arg) {
        arg = next_word(arg, tok, sizeof tok);
        if (!tok[0]) break;
        if (tok[0] == '-' && tok[1] && !have_pat) {
            for (int i = 1; tok[i]; i++) {
                if (tok[i] == 'i') g.icase = 1; else if (tok[i] == 'n') g.number = 1;
                else if (tok[i] == 'v') g.invert = 1; else if (tok[i] == 'c') g.count_only = 1;
                else if (tok[i] == 'l') g.list_only = 1; else if (tok[i] == 'r') recurse = 1;
                else { say("grep: opcao desconhecida\n"); return; }
            }
        } else if (!have_pat) {
            int i = 0;
            if (tok[0] == '"') { // aceita "varias palavras" entre aspas
                char *w = tok + 1; int k = 0;
                for (; w[k] && w[k] != '"'; k++) g.pat[k] = w[k];
                if (w[k] != '"') {                       // a aspa fecha mais pra frente
                    for (;;) {
                        if (!*arg) break;
                        g.pat[k++] = ' ';
                        arg = next_word(arg, tok, sizeof tok);
                        int j = 0;
                        for (; tok[j] && tok[j] != '"' && k < 127; j++) g.pat[k++] = tok[j];
                        if (tok[j] == '"') break;
                    }
                }
                g.pat[k] = 0;
            } else { while (tok[i] && i < 127) { g.pat[i] = tok[i]; i++; } g.pat[i] = 0; }
            have_pat = 1;
        } else if (nfiles < 8) {
            int i = 0; while (tok[i]) { files[nfiles][i] = tok[i]; i++; } files[nfiles][i] = 0; nfiles++;
        }
    }
    if (!have_pat) { say("Uso: grep [-i] [-n] [-v] [-c] [-l] [-r] <padrao> [arquivos...]\n"); return; }
    if (g.icase) for (int i = 0; g.pat[i]; i++) g.pat[i] = lower(g.pat[i]);
    g.with_name = nfiles > 1 || recurse;

    if (!nfiles) {
        sh_in_t in;
        if (sh_in_open("grep", "", &in) < 0) return;
        uint32_t h = grep_text(&g, "(entrada)", in.d, in.n);
        if (g.count_only) { say_num(h); terminal_putchar('\n'); }
        return;
    }
    for (int i = 0; i < nfiles; i++) {
        vfs_ent_t e;
        if (recurse && vfs_stat(files[i], &e) == 0 && e.is_dir) {
            int rc = fs_walk(files[i], grep_file, &g);
            if (rc < 0) { say("grep: "); say(vfs_strerror(rc)); terminal_putchar('\n'); }
        } else grep_file(files[i], 0, &g);
    }
}

// ---- head / tail -----------------------------------------------------------------------------------
static void do_head_tail(int is_tail, const char *arg) {
    int n = 10;
    arg = num_opt(arg, &n);
    char path[128]; next_word(arg, path, sizeof path);
    sh_in_t in;
    if (sh_in_open(is_tail ? "tail" : "head", path, &in) < 0) return;
    line_t *ls; int cnt = split_lines(in.d, in.n, &ls);
    if (cnt < 0) { split_err(is_tail ? "tail" : "head", cnt); sh_in_close(&in); return; }
    int from = 0, to = cnt;
    if (is_tail) { if (cnt > n) from = cnt - n; } else if (cnt > n) to = n;
    for (int i = from; i < to; i++) put_line(&ls[i]);
    kfree(ls);
    sh_in_close(&in);
}

// ---- wc ----------------------------------------------------------------------------------------------
static void wc_count(const uint8_t *d, uint32_t n, uint32_t *l, uint32_t *w, uint32_t *c) {
    int in_word = 0;
    *l = *w = 0; *c = n;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t ch = d[i];
        if (ch == '\n') (*l)++;
        if (ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r') in_word = 0;
        else if (!in_word) { in_word = 1; (*w)++; }
    }
}
static void wc_print(int sl, int sw, int sc, uint32_t l, uint32_t w, uint32_t c, const char *name) {
    if (sl) { say_num(l); say("\t"); }
    if (sw) { say_num(w); say("\t"); }
    if (sc) { say_num(c); say("\t"); }
    say(name); terminal_putchar('\n');
}
static void do_wc(const char *arg) {
    int sl = 0, sw = 0, sc = 0, nfiles = 0;
    char tok[128], files[8][128];
    while (*arg) {
        arg = next_word(arg, tok, sizeof tok);
        if (!tok[0]) break;
        if (tok[0] == '-' && tok[1]) {
            for (int i = 1; tok[i]; i++) { if (tok[i] == 'l') sl = 1; else if (tok[i] == 'w') sw = 1; else if (tok[i] == 'c') sc = 1; }
        } else if (nfiles < 8) { int i = 0; while (tok[i]) { files[nfiles][i] = tok[i]; i++; } files[nfiles][i] = 0; nfiles++; }
    }
    if (!sl && !sw && !sc) sl = sw = sc = 1;
    uint32_t tl = 0, tw = 0, tc = 0;
    if (!nfiles) {
        sh_in_t in; if (sh_in_open("wc", "", &in) < 0) return;
        uint32_t l, w, c; wc_count(in.d, in.n, &l, &w, &c); wc_print(sl, sw, sc, l, w, c, "");
        return;
    }
    for (int i = 0; i < nfiles; i++) {
        sh_in_t in; if (sh_in_open("wc", files[i], &in) < 0) continue;
        uint32_t l, w, c; wc_count(in.d, in.n, &l, &w, &c);
        wc_print(sl, sw, sc, l, w, c, files[i]);
        tl += l; tw += w; tc += c;
        sh_in_close(&in);
    }
    if (nfiles > 1) wc_print(sl, sw, sc, tl, tw, tc, "total");
}

// ---- sort / uniq -------------------------------------------------------------------------------------------
static int g_sort_num, g_sort_rev, g_sort_fold;

static int line_cmp(const line_t *a, const line_t *b) {
    if (g_sort_num) {
        long x = 0, y = 0; int sx = 1, sy = 1;
        uint32_t i = 0, j = 0;
        while (i < a->n && a->p[i] == ' ') i++;
        while (j < b->n && b->p[j] == ' ') j++;
        if (i < a->n && a->p[i] == '-') { sx = -1; i++; }
        if (j < b->n && b->p[j] == '-') { sy = -1; j++; }
        for (; i < a->n && is_digit((char)a->p[i]); i++) x = x * 10 + (a->p[i] - '0');
        for (; j < b->n && is_digit((char)b->p[j]); j++) y = y * 10 + (b->p[j] - '0');
        x *= sx; y *= sy;
        if (x != y) return x < y ? -1 : 1;
    }
    uint32_t n = a->n < b->n ? a->n : b->n;
    for (uint32_t i = 0; i < n; i++) {
        char x = (char)a->p[i], y = (char)b->p[i];
        if (g_sort_fold) { x = lower(x); y = lower(y); }
        if (x != y) return (uint8_t)x < (uint8_t)y ? -1 : 1;
    }
    return a->n == b->n ? 0 : (a->n < b->n ? -1 : 1);
}
static int cmp_dir(const line_t *a, const line_t *b) { int c = line_cmp(a, b); return g_sort_rev ? -c : c; }

static void do_sort(const char *arg) {
    int uniq = 0, nfiles = 0;
    char tok[128], path[128]; path[0] = 0;
    g_sort_num = g_sort_rev = g_sort_fold = 0;
    while (*arg) {
        arg = next_word(arg, tok, sizeof tok);
        if (!tok[0]) break;
        if (tok[0] == '-' && tok[1]) {
            for (int i = 1; tok[i]; i++) { if (tok[i] == 'r') g_sort_rev = 1; else if (tok[i] == 'n') g_sort_num = 1; else if (tok[i] == 'u') uniq = 1; else if (tok[i] == 'f') g_sort_fold = 1; }
        } else if (!nfiles) { int i = 0; while (tok[i]) { path[i] = tok[i]; i++; } path[i] = 0; nfiles = 1; }
    }
    sh_in_t in; if (sh_in_open("sort", path, &in) < 0) return;
    line_t *ls; int cnt = split_lines(in.d, in.n, &ls);
    if (cnt < 0) { split_err("sort", cnt); sh_in_close(&in); return; }
    for (int gap = cnt / 2; gap > 0; gap /= 2)                  // Shell sort
        for (int i = gap; i < cnt; i++) {
            line_t t = ls[i]; int j = i;
            while (j >= gap && cmp_dir(&ls[j - gap], &t) > 0) { ls[j] = ls[j - gap]; j -= gap; }
            ls[j] = t;
        }
    for (int i = 0; i < cnt; i++) {
        if (uniq && i && line_cmp(&ls[i - 1], &ls[i]) == 0) continue;
        put_line(&ls[i]);
    }
    kfree(ls); sh_in_close(&in);
}

static void do_uniq(const char *arg) {
    int count = 0, dups = 0;
    char tok[128], path[128]; path[0] = 0;
    while (*arg) {
        arg = next_word(arg, tok, sizeof tok);
        if (!tok[0]) break;
        if (tok[0] == '-' && tok[1]) { for (int i = 1; tok[i]; i++) { if (tok[i] == 'c') count = 1; else if (tok[i] == 'd') dups = 1; } }
        else if (!path[0]) { int i = 0; while (tok[i]) { path[i] = tok[i]; i++; } path[i] = 0; }
    }
    sh_in_t in; if (sh_in_open("uniq", path, &in) < 0) return;
    line_t *ls; int cnt = split_lines(in.d, in.n, &ls);
    if (cnt < 0) { split_err("uniq", cnt); sh_in_close(&in); return; }
    g_sort_num = g_sort_rev = g_sort_fold = 0;
    for (int i = 0; i < cnt; ) {
        int j = i + 1;
        while (j < cnt && line_cmp(&ls[i], &ls[j]) == 0) j++;
        if (!dups || j - i > 1) {
            if (count) { say_num((uint32_t)(j - i)); say("\t"); }
            put_line(&ls[i]);
        }
        i = j;
    }
    kfree(ls); sh_in_close(&in);
}

// ---- cmp / diff ---------------------------------------------------------------------------------------------
static void do_cmp(const char *arg) {
    char a[128], b[128];
    arg = next_word(arg, a, sizeof a); next_word(arg, b, sizeof b);
    if (!a[0] || !b[0]) { say("Uso: cmp <arquivo1> <arquivo2>\n"); return; }
    sh_in_t x, y;
    if (sh_in_open("cmp", a, &x) < 0) return;
    if (sh_in_open("cmp", b, &y) < 0) { sh_in_close(&x); return; }
    uint32_t n = x.n < y.n ? x.n : y.n, i = 0, line = 1;
    while (i < n && x.d[i] == y.d[i]) { if (x.d[i] == '\n') line++; i++; }
    if (i < n) { say(a); say(" e "); say(b); say(" diferem: byte "); say_num(i + 1); say(", linha "); say_num(line); terminal_putchar('\n'); }
    else if (x.n != y.n) { say(x.n < y.n ? a : b); say(" e um comeco do outro (tamanhos "); say_num(x.n); say(" e "); say_num(y.n); say(")\n"); }
    else say("Arquivos iguais.\n");
    sh_in_close(&x); sh_in_close(&y);
}

static uint32_t line_hash(const line_t *l) {
    uint32_t h = 5381;
    for (uint32_t i = 0; i < l->n; i++) h = ((h << 5) + h) ^ l->p[i];
    return h;
}
static int line_eq(const line_t *a, const line_t *b) {
    if (a->n != b->n) return 0;
    for (uint32_t i = 0; i < a->n; i++) if (a->p[i] != b->p[i]) return 0;
    return 1;
}

#define DIFF_MAX_CELLS 200000u

static void do_diff(const char *arg) {
    char na[128], nb[128];
    arg = next_word(arg, na, sizeof na); next_word(arg, nb, sizeof nb);
    if (!na[0] || !nb[0]) { say("Uso: diff <arquivo1> <arquivo2>\n"); return; }
    sh_in_t x, y;
    if (sh_in_open("diff", na, &x) < 0) return;
    if (sh_in_open("diff", nb, &y) < 0) { sh_in_close(&x); return; }
    line_t *A = 0, *B = 0; uint16_t *T = 0;
    int n = split_lines(x.d, x.n, &A), m = n < 0 ? n : split_lines(y.d, y.n, &B);
    if (n < 0 || m < 0) { split_err("diff", n < 0 ? n : m); goto out; }

    int p = 0;                                                  // tira o comeco e o fim iguais
    while (p < n && p < m && line_eq(&A[p], &B[p])) p++;
    int s = 0;
    while (s < n - p && s < m - p && line_eq(&A[n - 1 - s], &B[m - 1 - s])) s++;
    int n2 = n - p - s, m2 = m - p - s;
    if (n2 == 0 && m2 == 0) { say("Arquivos iguais.\n"); goto out; }
    if ((uint32_t)(n2 + 1) * (uint32_t)(m2 + 1) > DIFF_MAX_CELLS) {
        say("diff: os arquivos sao diferentes demais pra comparar linha a linha (use cmp)\n"); goto out;
    }
    uint32_t W = (uint32_t)m2 + 1;
    T = (uint16_t *)kmalloc((uint32_t)(n2 + 1) * W * 2);
    if (!T) { say("diff: sem memoria\n"); goto out; }
    for (uint32_t k = 0; k < (uint32_t)(n2 + 1) * W; k++) T[k] = 0;
    uint32_t *HA = 0;                                           // hashes pra comparar rapido
    (void)HA;
    for (int i = n2 - 1; i >= 0; i--)
        for (int j = m2 - 1; j >= 0; j--) {
            if (line_eq(&A[p + i], &B[p + j])) T[i * W + j] = T[(i + 1) * W + j + 1] + 1;
            else { uint16_t u = T[(i + 1) * W + j], v = T[i * W + j + 1]; T[i * W + j] = u > v ? u : v; }
        }
    say("--- "); say(na); say("\n+++ "); say(nb); terminal_putchar('\n');
    int i = 0, j = 0, in_hunk = 0;
    while (i < n2 || j < m2) {
        if (i < n2 && j < m2 && line_eq(&A[p + i], &B[p + j])) { in_hunk = 0; i++; j++; continue; }
        if (!in_hunk) {
            say("@@ -"); say_num((uint32_t)(p + i + 1)); say(" +"); say_num((uint32_t)(p + j + 1)); say(" @@\n");
            in_hunk = 1;
        }
        if (j < m2 && (i == n2 || T[i * W + j + 1] >= T[(i + 1) * W + j])) { terminal_putchar('+'); put_line(&B[p + j]); j++; }
        else { terminal_putchar('-'); put_line(&A[p + i]); i++; }
    }
out:
    if (T) kfree(T);
    if (A) kfree(A);
    if (B) kfree(B);
    sh_in_close(&x); sh_in_close(&y);
}

// ---- echo / touch ---------------------------------------------------------------------------------------------
static void do_echo(const char *arg) {
    int nl = 1;
    if (arg[0] == '-' && arg[1] == 'n' && (arg[2] == ' ' || !arg[2])) { nl = 0; arg += 2; while (*arg == ' ') arg++; }
    say(arg);
    if (nl) terminal_putchar('\n');
}

static void do_touch(const char *arg) {
    char path[128];
    int any = 0;
    while (*arg) {
        arg = next_word(arg, path, sizeof path);
        if (!path[0]) break;
        any = 1;
        vfs_ent_t e;
        if (vfs_stat(path, &e) == 0) continue;                  // ja existe: nada a fazer
        int rc = vfs_save(path, "", 0);
        if (rc < 0) { say("touch: "); say(path); say(": "); say(vfs_strerror(rc)); terminal_putchar('\n'); }
    }
    if (!any) say("Uso: touch <arquivo...>\n");
}

int text_shell_command(const char *cmd) {
    const char *a;
    if ((a = word_after(cmd, "more")))  { do_more(a); return 1; }
    if ((a = word_after(cmd, "grep")))  { do_grep(a); return 1; }
    if ((a = word_after(cmd, "head")))  { do_head_tail(0, a); return 1; }
    if ((a = word_after(cmd, "tail")))  { do_head_tail(1, a); return 1; }
    if ((a = word_after(cmd, "wc")))    { do_wc(a); return 1; }
    if ((a = word_after(cmd, "sort")))  { do_sort(a); return 1; }
    if ((a = word_after(cmd, "uniq")))  { do_uniq(a); return 1; }
    if ((a = word_after(cmd, "cmp")))   { do_cmp(a); return 1; }
    if ((a = word_after(cmd, "diff")))  { do_diff(a); return 1; }
    if ((a = word_after(cmd, "echo")))  { do_echo(a); return 1; }
    if ((a = word_after(cmd, "touch"))) { do_touch(a); return 1; }
    return 0;
}
