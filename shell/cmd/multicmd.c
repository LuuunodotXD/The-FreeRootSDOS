// multicmd.c - del, md, rmdir, copy e move com varios argumentos e curingas.
//
//   del   [-v] [-q] [-f] <alvo>...          arquivos e pastas VAZIAS (mais seguro)
//   md    <pasta>...                        cria varias pastas de uma vez
//   rmdir <pasta>...                        remove pastas com tudo que tem dentro
//   copy  [-v] [-q] [-n] <origem>... <destino>
//   move  [-v] [-q] [-n] <origem>... <destino>
//   rename [-v] [-q] <origem> <novo>        (tambem 'ren'; aceita * e ? nos dois lados: ren *.TXT *.BAK)
//
// Os nomes podem ter * e ? no ultimo pedaco (ex.: *.TXT, A:LOG?.BAK, docs/*.C). O curinga so casa
// arquivos: pasta so entra se voce escrever o nome dela. O del nunca apaga pasta cheia: pra isso e o rmdir.
// Com varias origens, o destino tem que ser uma pasta que ja existe. Pasta de origem vai inteira.
#include <stdint.h>
#include "multicmd.h"
#include "filecmd.h"
#include "fileops.h"
#include "terminal.h"
#include "vfs.h"
#include "kmalloc.h"

#define PMAX     96      // tamanho maximo de um caminho
#define MAXTOK   24      // quantos argumentos a linha pode ter
#define MAXFILES 256     // quantos arquivos um curinga pode juntar

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void say(const char *s) { terminal_writestring(s); }
static void say_num(uint32_t v) {
    char b[12]; int i = 11; b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    terminal_writestring(b + i);
}
static void scopy(char *d, const char *s, int n) { int i = 0; while (s[i] && i < n - 1) { d[i] = s[i]; i++; } d[i] = 0; }

// "del" + resto da linha -> devolve o resto (sem espacos na frente), ou 0 se a linha nao e esse comando
static const char *word_after(const char *cmd, const char *p) {
    while (*p) { char c = *cmd++; if (c >= 'A' && c <= 'Z') c += 32; if (c != *p++) return 0; }
    if (*cmd && *cmd != ' ') return 0;
    while (*cmd == ' ') cmd++;
    return cmd;
}

// ---- argumentos ---------------------------------------------------------------------------
typedef struct {
    char tok[MAXTOK][PMAX];     // os argumentos que nao sao opcao
    int  n;
    int  v, q, f, nover;        // -v mostra tudo, -q so erros, -f ignora o que nao existe, -n nao sobrescreve
} args_t;

// Separa a linha em opcoes e argumentos. 'ok' lista as letras de opcao aceitas. 0 = ok, -1 = erro (ja avisou)
static int parse_args(const char *a, args_t *x, const char *ok, const char *who) {
    x->n = 0; x->v = x->q = x->f = x->nover = 0;
    while (*a) {
        while (*a == ' ') a++;
        if (!*a) break;
        char w[PMAX]; int i = 0;
        while (*a && *a != ' ') { if (i < PMAX - 1) w[i++] = *a; a++; }
        w[i] = 0;
        if (w[0] == '-' && w[1]) {
            for (int k = 1; w[k]; k++) {
                char c = w[k]; int known = (c == 'r' || c == 'R');            // -r ainda e aceito, mas nao precisa
                for (int j = 0; ok[j]; j++) if (ok[j] == c) known = 1;
                if (!known) { say(who); say(": opcao desconhecida -"); terminal_putchar(c); terminal_putchar('\n'); return -1; }
                if (c == 'v') x->v = 1; else if (c == 'q') x->q = 1; else if (c == 'f') x->f = 1; else if (c == 'n') x->nover = 1;
            }
            continue;
        }
        if (x->n >= MAXTOK) { say(who); say(": argumentos demais (maximo "); say_num(MAXTOK); say(")\n"); return -1; }
        scopy(x->tok[x->n++], w, PMAX);
    }
    return 0;
}

static void err_item(const char *who, const char *path, int rc) {
    say(who); say(": "); say(path); say(": "); say(vfs_strerror(rc)); terminal_putchar('\n');
}

// ---- curingas ------------------------------------------------------------------------------
typedef struct { char (*p)[PMAX]; int n; } plist_t;

static int has_wild(const char *s) { for (; *s; s++) if (*s == '*' || *s == '?') return 1; return 0; }

// onde comeca o nome (depois da ultima / ou :)
static int base_start(const char *path) {
    int b = 0;
    for (int i = 0; path[i]; i++) if (path[i] == '/' || path[i] == ':') b = i + 1;
    return b;
}

typedef struct { const char *pat; const char *prefix; plist_t *l; int full; } xctx_t;

static int x_cb(const vfs_ent_t *e, void *ud) {
    xctx_t *c = (xctx_t *)ud;
    if (e->is_dir || !wild_match(c->pat, e->name)) return 0;
    if (c->l->n >= MAXFILES) { c->full = 1; return 1; }
    char *dst = c->l->p[c->l->n++];
    scopy(dst, c->prefix, PMAX);
    int n = slen(dst);
    scopy(dst + n, e->name, PMAX - n);
    return 0;
}

// Junta em 'l' os caminhos que o argumento 'tok' representa. 0 = ok, -1 = erro (ja avisou).
// *wild vira 1 se o argumento tinha curinga.
static int expand_one(const char *tok, plist_t *l, int *wild, const char *who) {
    int b = base_start(tok);
    if (!has_wild(tok + b)) {
        if (has_wild(tok)) { say(who); say(": curinga so vale no nome do arquivo, nao na pasta\n"); return -1; }
        if (l->n >= MAXFILES) { say(who); say(": muitos itens (maximo "); say_num(MAXFILES); say(")\n"); return -1; }
        scopy(l->p[l->n++], tok, PMAX);
        return 0;
    }
    for (int i = 0; i < b; i++)                           // curinga na parte da pasta nao rola
        if (tok[i] == '*' || tok[i] == '?') { say(who); say(": curinga so vale no nome do arquivo, nao na pasta\n"); return -1; }
    *wild = 1;
    char prefix[PMAX], dir[PMAX];
    for (int i = 0; i < b && i < PMAX - 1; i++) prefix[i] = tok[i];
    prefix[b < PMAX - 1 ? b : PMAX - 1] = 0;
    scopy(dir, prefix, PMAX);
    int dl = slen(dir);                                   // "docs/" -> "docs", mas "/" e "A:/" ficam como estao
    if (dl > 1 && dir[dl - 1] == '/' && dir[dl - 2] != ':') dir[dl - 1] = 0;
    xctx_t c = { tok + b, prefix, l, 0 };
    int before = l->n;
    int rc = vfs_listdir(dir, x_cb, &c);
    if (rc < 0) { err_item(who, tok, rc); return -1; }
    if (c.full) { say(who); say(": muitos arquivos casam (maximo "); say_num(MAXFILES); say(")\n"); return -1; }
    if (l->n == before) { say(who); say(": nenhum arquivo casa com "); say(tok); terminal_putchar('\n'); return -1; }
    return 0;
}

static int expand_range(const args_t *x, int from, int to, plist_t *l, int *wild, const char *who) {
    for (int i = from; i < to; i++) if (expand_one(x->tok[i], l, wild, who)) return -1;
    return 0;
}

static int list_alloc(plist_t *l) {
    l->n = 0;
    l->p = (char (*)[PMAX])kmalloc((uint32_t)MAXFILES * PMAX);
    if (!l->p) { say("Sem memoria.\n"); return -1; }
    return 0;
}

// Resumo no fim quando mexeu em mais de um item: "3 removidos, 1 com erro"
static void summary(int ok, int bad, const char *verbo_pl, const char *verbo_sg) {
    say_num((uint32_t)ok); terminal_putchar(' '); say(ok == 1 ? verbo_sg : verbo_pl);
    if (bad) { say(", "); say_num((uint32_t)bad); say(bad == 1 ? " com erro" : " com erros"); }
    terminal_putchar('\n');
}

// ---- del -----------------------------------------------------------------------------------
static void do_del(const char *a) {
    args_t x;
    if (parse_args(a, &x, "vqf", "del")) return;
    if (x.n == 0) { say("Uso: del [-v] [-q] [-f] <alvo>...   (aceita * e ?; so pasta vazia, use rmdir pra pasta cheia)\n"); return; }
    plist_t l; if (list_alloc(&l)) return;
    int wild = 0;
    if (expand_range(&x, 0, x.n, &l, &wild, "del")) { kfree(l.p); return; }
    int ok = 0, bad = 0, last_dir = 0;
    for (int i = 0; i < l.n; i++) {
        vfs_ent_t e;
        int rc = vfs_stat(l.p[i], &e);
        if (rc < 0) {
            if (x.f && rc == VFS_ENOENT) continue;             // -f: o que nao existe nao e problema
            err_item("del", l.p[i], rc); bad++; continue;
        }
        rc = e.is_dir ? vfs_rmdir(l.p[i]) : vfs_remove(l.p[i]);          // pasta so se estiver vazia
        if (rc < 0) {
            err_item("del", l.p[i], rc);
            if (rc == VFS_ENOTEMPTY) say("     (use rmdir pra apagar a pasta com tudo que tem dentro)\n");
            bad++; continue;
        }
        ok++; last_dir = e.is_dir;
        if (x.v) { say("removido: "); say(l.p[i]); terminal_putchar('\n'); }
    }
    if (x.q) { kfree(l.p); return; }
    if (l.n == 1 && ok == 1 && !x.v) say(last_dir ? "Pasta removida.\n" : "Deletado.\n");
    else if (l.n > 1 || bad) summary(ok, bad, "removidos", "removido");
    kfree(l.p);
}

// ---- md / rmdir ----------------------------------------------------------------------------
static void do_dirs(const char *a, int make) {
    const char *who = make ? "md" : "rmdir";
    args_t x;
    if (parse_args(a, &x, "vq", who)) return;
    if (x.n == 0) { say(make ? "Uso: md <pasta>...\n" : "Uso: rmdir <pasta>...\n"); return; }
    int ok = 0, bad = 0;
    for (int i = 0; i < x.n; i++) {
        int rc = make ? vfs_mkdir(x.tok[i]) : vfs_remove_tree(x.tok[i]);       // rmdir leva tudo que tem dentro
        if (rc < 0) { err_item(who, x.tok[i], rc); bad++; continue; }
        ok++;
        if (x.v) { say(make ? "criada: " : "removida: "); say(x.tok[i]); terminal_putchar('\n'); }
    }
    if (x.q) return;
    if (x.n == 1 && ok == 1 && !x.v) say(make ? "Pasta criada.\n" : "Pasta removida.\n");
    else if (x.n > 1 || bad) summary(ok, bad, make ? "pastas criadas" : "pastas removidas", make ? "pasta criada" : "pasta removida");
}

// ---- copy / move ---------------------------------------------------------------------------
// monta "pasta/NOME" pra conferir se ja existe (so pro -n)
static void join_target(char *out, const char *dest, const char *src) {
    scopy(out, dest, PMAX);
    int n = slen(out);
    if (n > 0 && out[n - 1] != '/' && out[n - 1] != ':') { if (n < PMAX - 1) { out[n++] = '/'; out[n] = 0; } }
    scopy(out + n, src + base_start(src), PMAX - n);
}

static void do_copy_move(const char *a, int is_move) {
    const char *who = is_move ? "move" : "copy";
    args_t x;
    if (parse_args(a, &x, "vqn", who)) return;
    if (x.n < 2) {
        say(is_move ? "Uso: move [-v] [-q] [-n] <origem>... <destino>\n" : "Uso: copy [-v] [-q] [-n] <origem>... <destino>\n");
        say("     (aceita * e ?; com varias origens o destino e uma pasta existente)\n");
        return;
    }
    const char *dest = x.tok[x.n - 1];
    plist_t l; if (list_alloc(&l)) return;
    int wild = 0;
    if (expand_range(&x, 0, x.n - 1, &l, &wild, who)) { kfree(l.p); return; }

    vfs_ent_t de;
    int dest_dir = (vfs_stat(dest, &de) == 0 && de.is_dir);

    // Um arquivo so, sem curinga, pra um nome novo: o jeito de sempre (copia com outro nome)
    if (l.n == 1 && !wild && !dest_dir) {
        vfs_ent_t se;
        int rc = vfs_stat(l.p[0], &se);
        if (rc == 0 && se.is_dir) { say(who); say(": pra levar uma pasta, o destino tem que ser uma pasta que ja existe\n"); kfree(l.p); return; }
        if (rc == 0) rc = is_move ? vfs_move(l.p[0], dest) : vfs_copy(l.p[0], dest);
        if (rc < 0) err_item(who, l.p[0], rc);
        else if (!x.q) {
            if (x.v) { say(is_move ? "movido: " : "copiado: "); say(l.p[0]); say(" -> "); say(dest); terminal_putchar('\n'); }
            else say(is_move ? "Movido.\n" : "Copiado.\n");
        }
        kfree(l.p);
        return;
    }
    if (!dest_dir) { say(who); say(": com varios itens o destino tem que ser uma pasta que ja existe\n"); kfree(l.p); return; }

    int ok = 0, bad = 0, skipped = 0;
    for (int i = 0; i < l.n; i++) {
        vfs_ent_t se;
        int rc = vfs_stat(l.p[i], &se);
        if (rc < 0) { err_item(who, l.p[i], rc); bad++; continue; }
        if (x.nover && !se.is_dir) {                           // -n: deixa em paz o que ja existe la
            char t[PMAX]; vfs_ent_t te;
            join_target(t, dest, l.p[i]);
            if (vfs_stat(t, &te) == 0) { skipped++; if (x.v) { say("pulado (ja existe): "); say(t); terminal_putchar('\n'); } continue; }
        }
        if (se.is_dir) rc = fo_transfer(l.p[i], dest, is_move, 0, 0);       // pasta inteira, sem sobrescrever (usa NOME~1)
        else rc = is_move ? vfs_move(l.p[i], dest) : vfs_copy(l.p[i], dest);
        if (rc < 0) { err_item(who, l.p[i], rc); bad++; continue; }
        ok++;
        if (x.v) { say(is_move ? "movido: " : "copiado: "); say(l.p[i]); terminal_putchar('\n'); }
    }
    if (!x.q) {
        say_num((uint32_t)ok); say(is_move ? (ok == 1 ? " movido" : " movidos") : (ok == 1 ? " copiado" : " copiados"));
        if (skipped) { say(", "); say_num((uint32_t)skipped); say(skipped == 1 ? " pulado" : " pulados"); }
        if (bad) { say(", "); say_num((uint32_t)bad); say(bad == 1 ? " com erro" : " com erros"); }
        terminal_putchar('\n');
    }
    kfree(l.p);
}

// ---- rename com mascara -------------------------------------------------------------------
// Aplica a mascara 'mask' (ex.: "*.BAK", "NOVO??.*") ao nome 'src' e monta o nome novo em 'out'.
// Como no DOS: nome e extensao sao tratados separadamente; '*' leva o resto da parte, '?' leva um
// caractere na mesma posicao e qualquer outra letra vai como esta.
static void mask_part(const char *sp, int sl, const char *mp, int ml, char *out, int *o, int cap) {
    int si = 0;
    for (int i = 0; i < ml; i++) {
        if (mp[i] == '*') {
            while (si < sl && *o < cap - 1) out[(*o)++] = sp[si++];
            break;                                         // o que vem depois do '*' nao conta
        }
        if (mp[i] == '?') { if (si < sl && *o < cap - 1) out[(*o)++] = sp[si]; si++; }
        else { if (*o < cap - 1) out[(*o)++] = mp[i]; si++; }
    }
}

static int last_dot(const char *s) {
    int d = -1;
    for (int i = 0; s[i]; i++) if (s[i] == '.') d = i;
    return d;
}

static void apply_mask(const char *src, const char *mask, char *out, int cap) {
    int sd = last_dot(src), md = last_dot(mask);
    int sbl = sd < 0 ? slen(src) : sd;
    int mbl = md < 0 ? slen(mask) : md;
    int o = 0;
    mask_part(src, sbl, mask, mbl, out, &o, cap);
    if (md >= 0) {                                         // a mascara tem extensao: monta ".ext"
        int before = o;
        if (o < cap - 1) out[o++] = '.';
        int ext_start = o;
        const char *se = sd < 0 ? "" : src + sd + 1;
        mask_part(se, slen(se), mask + md + 1, slen(mask + md + 1), out, &o, cap);
        if (o == ext_start) o = before;                    // extensao ficou vazia: sem ponto sobrando
    }
    out[o] = 0;
}

static void do_rename(const char *a) {
    args_t x;
    if (parse_args(a, &x, "vq", "rename")) return;
    if (x.n != 2) {
        say("Uso: rename [-v] [-q] <antigo> <novo>\n");
        say("     (aceita * e ?: rename *.TXT *.BAK  troca a extensao de todos os .TXT)\n");
        return;
    }
    const char *to = x.tok[1];
    int tb = base_start(to);
    int dest_wild = has_wild(to + tb);
    if (has_wild(to) && !dest_wild) { say("rename: curinga so vale no nome do arquivo, nao na pasta\n"); return; }
    if (dest_wild && tb) { say("rename: com curinga o novo nome e so um nome, sem pasta nem unidade\n"); return; }

    plist_t l; if (list_alloc(&l)) return;
    int wild = 0;
    if (expand_one(x.tok[0], &l, &wild, "rename")) { kfree(l.p); return; }

    int ok = 0, bad = 0;
    for (int i = 0; i < l.n; i++) {
        char nn[PMAX];
        if (dest_wild) apply_mask(l.p[i] + base_start(l.p[i]), to, nn, sizeof nn);
        else scopy(nn, to, PMAX);
        if (!nn[0]) { err_item("rename", l.p[i], VFS_EINVAL); bad++; continue; }
        int rc = vfs_rename(l.p[i], nn);
        if (rc < 0) { err_item("rename", l.p[i], rc); bad++; continue; }
        ok++;
        if (x.v) { say("renomeado: "); say(l.p[i]); say(" -> "); say(nn); terminal_putchar('\n'); }
    }
    if (!x.q) {
        if (l.n == 1 && !wild && ok == 1 && !x.v) say("Renomeado.\n");      // a mensagem de sempre
        else if (l.n > 1 || wild) summary(ok, bad, "renomeados", "renomeado");
    }
    kfree(l.p);
}

int multi_shell_command(const char *cmd) {
    const char *a;
    if ((a = word_after(cmd, "del")))   { do_del(a); return 1; }
    if ((a = word_after(cmd, "md")))    { do_dirs(a, 1); return 1; }
    if ((a = word_after(cmd, "mkdir"))) { do_dirs(a, 1); return 1; }
    if ((a = word_after(cmd, "rmdir"))) { do_dirs(a, 0); return 1; }
    if ((a = word_after(cmd, "rd")))    { do_dirs(a, 0); return 1; }
    if ((a = word_after(cmd, "copy")))  { do_copy_move(a, 0); return 1; }
    if ((a = word_after(cmd, "move")))  { do_copy_move(a, 1); return 1; }
    if ((a = word_after(cmd, "rename"))) { do_rename(a); return 1; }
    if ((a = word_after(cmd, "ren")))    { do_rename(a); return 1; }
    return 0;
}
