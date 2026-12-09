// envcmd.c - comandos das variaveis de ambiente.
//
//   NOME=valor               cria/atualiza uma variavel local (so deste terminal)
//   set [-g] NOME=valor      o mesmo; -g cria global. Tambem vale "set NOME valor". "set" sozinho lista tudo
//   export NOME=valor        cria global (vale em todos os terminais)
//   export NOME              passa a local pra global. "export" sozinho lista as globais
//   unset [-g] NOME...       apaga (a local; se nao tem, a global). Aceita * e ? so nas locais; -g so nas globais
//   env [-g|-l|-a] [padrao]  lista (-g so globais, -l so locais, -a inclui as embutidas)
//   env save|load [-g|-l]    grava / le em C:/.VAR/ENV.VAR (globais) e C:/.VAR/ENVn.VAR (locais do terminal)
//   env clear                apaga as locais deste terminal
//
// Valor com aspas ("ola mundo") perde as aspas. Variaveis embutidas: PWD, DRIVE, TTY, TTYNAME.
#include <stdint.h>
#include "envcmd.h"
#include "env.h"
#include "tty.h"
#include "filecmd.h"
#include "terminal.h"
#include "vfs.h"

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void say(const char *s) { terminal_writestring(s); }
static void scopy(char *d, const char *s, int n) { int i = 0; while (s[i] && i < n - 1) { d[i] = s[i]; i++; } d[i] = 0; }
static int is_alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
static int is_alnum(char c) { return is_alpha(c) || (c >= '0' && c <= '9'); }
static int has_wild(const char *s) { for (; *s; s++) if (*s == '*' || *s == '?') return 1; return 0; }

static const char *word_after(const char *cmd, const char *p) {
    while (*p) { char c = *cmd++; if (c >= 'A' && c <= 'Z') c += 32; if (c != *p++) return 0; }
    if (*cmd && *cmd != ' ') return 0;
    while (*cmd == ' ') cmd++;
    return cmd;
}

// erro de variavel (codigos do env.h)
static void err(const char *who, const char *what, int rc) {
    say(who); say(": ");
    if (what && what[0]) { say(what); say(": "); }
    say(env_strerror(rc));
    terminal_putchar('\n');
}

// erro de disco (codigos do vfs.h)
static void err_vfs(const char *who, const char *what, int rc) {
    say(who); say(": ");
    if (what && what[0]) { say(what); say(": "); }
    say(vfs_strerror(rc));
    terminal_putchar('\n');
}

// Opcoes do comeco da linha: "-g -l -a". Devolve o resto. *bad = letra desconhecida (0 se nenhuma)
static const char *take_flags(const char *a, int *g, int *l, int *all, char *bad) {
    *g = *l = *all = 0; *bad = 0;
    while (a[0] == '-' && a[1] && a[1] != ' ') {
        int i = 1;
        for (; a[i] && a[i] != ' '; i++) {
            if (a[i] == 'g') *g = 1; else if (a[i] == 'l') *l = 1; else if (a[i] == 'a') *all = 1;
            else { *bad = a[i]; }
        }
        a += i;
        while (*a == ' ') a++;
    }
    return a;
}

// "NOME=valor" ou "NOME valor": separa nome e valor. 0 = ok, -1 = nao tem nome
// *has_value = 0 quando veio so o nome.
static int split_assign(const char *a, char *name, int nn, char *val, int vn, int *has_value) {
    int i = 0;
    while (is_alnum(a[i])) { if (i < nn - 1) name[i] = a[i]; i++; }
    int ni = i < nn - 1 ? i : nn - 1;
    name[ni] = 0;
    if (i == 0) return -1;
    *has_value = 0; val[0] = 0;
    if (a[i] == '=') { *has_value = 1; i++; }
    else if (a[i] == ' ') { while (a[i] == ' ') i++; if (a[i]) *has_value = 1; }
    else if (a[i]) return -1;                                       // "NOME,x": lixo grudado no nome
    if (*has_value) {
        while (a[i] == ' ') i++;
        int n = slen(a + i);
        while (n > 0 && (a[i + n - 1] == ' ' || a[i + n - 1] == '\t')) n--;
        const char *v = a + i;
        if (n >= 2 && v[0] == '"' && v[n - 1] == '"') { v++; n -= 2; }
        if (n >= vn) n = vn - 1;
        for (int k = 0; k < n; k++) val[k] = v[k];
        val[n] = 0;
    }
    return 0;
}

static void list_scope(int scope, const char *pat) {
    const char *n, *v;
    for (int i = 0; env_at(scope, i, &n, &v) == 0; i++) {
        if (pat && pat[0] && !wild_match(pat, n)) continue;
        say(n); terminal_putchar('='); say(v); terminal_putchar('\n');
    }
}

static const char *builtins[] = { "DRIVE", "PWD", "TTY", "TTYNAME" };

static void do_list(const char *a) {
    int g, l, all; char bad;
    const char *pat = take_flags(a, &g, &l, &all, &bad);
    if (bad) { say("env: opcao desconhecida -"); terminal_putchar(bad); terminal_putchar('\n'); return; }
    if (!g || l) list_scope(ENV_LOCAL, pat);           // sem opcao: locais e depois globais
    if (!l || g) list_scope(ENV_GLOBAL, pat);
    if (all) for (int i = 0; i < 4; i++) {
        if (pat && pat[0] && !wild_match(pat, builtins[i])) continue;
        say(builtins[i]); terminal_putchar('='); say(env_get(builtins[i])); terminal_putchar('\n');
    }
}

// set / NOME=valor / export NOME=valor
static void do_assign(const char *who, const char *a, int global) {
    char name[ENV_NAME_LEN + 2], val[ENV_VAL_LEN + 2]; int hv;
    if (split_assign(a, name, sizeof name, val, sizeof val, &hv) < 0) { say(who); say(": nome de variavel invalido\n"); return; }
    if (!hv) {                                             // so o nome: mostra
        const char *v = 0;
        int w = env_where(name, &v);
        if (!w) { say(who); say(": "); say(name); say(": nao definida\n"); return; }
        say(name); terminal_putchar('='); say(v); terminal_putchar('\n');
        return;
    }
    int rc = global ? env_set_global(name, val) : env_set(name, val);
    if (rc) err(who, name, rc);
}

static void do_unset(const char *a) {
    int g, l, all; char bad;
    a = take_flags(a, &g, &l, &all, &bad);
    if (bad) { say("unset: opcao desconhecida -"); terminal_putchar(bad); terminal_putchar('\n'); return; }
    if (!*a) { say("Uso: unset [-g] <nome>...   (aceita * e ? nas variaveis locais ou, com -g, nas globais)\n"); return; }
    while (*a) {
        char w[ENV_NAME_LEN + 2]; int k = 0;
        while (*a && *a != ' ') { if (k < (int)sizeof w - 1) w[k++] = *a; a++; }
        w[k] = 0;
        while (*a == ' ') a++;
        int scope = g ? ENV_GLOBAL : ENV_LOCAL;
        if (has_wild(w)) {
            int found = 0;
            for (int i = 0; i < env_count(scope); ) {      // apaga e nao avanca: a lista anda sozinha
                const char *n, *v; env_at(scope, i, &n, &v);
                if (wild_match(w, n)) { char nm[ENV_NAME_LEN + 1]; scopy(nm, n, sizeof nm); env_unset(nm, scope); found++; }
                else i++;
            }
            if (!found) { say("unset: "); say(w); say(": nenhuma variavel casa\n"); }
            continue;
        }
        int rc = env_unset(w, scope);
        if (rc && !g) rc = env_unset(w, ENV_GLOBAL);       // sem -g: a local, e se nao tem, a global
        if (rc) err("unset", w, rc);
    }
}

static void do_save_load(int save, const char *a) {
    int g, l, all; char bad;
    take_flags(a, &g, &l, &all, &bad);
    if (bad) { say("env: opcao desconhecida -"); terminal_putchar(bad); terminal_putchar('\n'); return; }
    int do_g = (!l || g), do_l = (!g || l);
    int tty = tty_current();
    if (do_g) {
        int rc = save ? env_save(-1) : env_load(-1);
        if (rc < 0 && !(rc == VFS_ENOENT && !save)) err_vfs("env", "C:/.VAR/ENV.VAR", rc);
        else if (save) say("Globais salvas em C:/.VAR/ENV.VAR\n");
        else if (rc >= 0) { terminal_writestring("Globais carregadas: "); char b[12]; int i = 11; b[i] = 0; int v = rc; do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v); say(b + i); terminal_putchar('\n'); }
        else say("Nao tem C:/.VAR/ENV.VAR ainda.\n");
    }
    if (do_l) {
        int rc = save ? env_save(tty) : env_load(tty);
        if (rc < 0 && !(rc == VFS_ENOENT && !save)) err_vfs("env", "variaveis locais", rc);
        else if (save) say("Locais deste terminal salvas em C:/.VAR/ENV<n>.VAR\n");
        else if (rc >= 0) { terminal_writestring("Locais carregadas: "); char b[12]; int i = 11; b[i] = 0; int v = rc; do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v); say(b + i); terminal_putchar('\n'); }
        else say("Este terminal ainda nao tem variaveis salvas.\n");
    }
}

static void do_env(const char *a) {
    const char *r;
    if ((r = word_after(a, "save"))) { do_save_load(1, r); return; }
    if ((r = word_after(a, "load"))) { do_save_load(0, r); return; }
    if (word_after(a, "clear")) {
        while (env_count(ENV_LOCAL) > 0) {
            const char *n, *v; env_at(ENV_LOCAL, 0, &n, &v);
            char nm[ENV_NAME_LEN + 1]; scopy(nm, n, sizeof nm);
            env_unset(nm, ENV_LOCAL);
        }
        say("Variaveis locais apagadas.\n");
        return;
    }
    do_list(a);
}

// A linha comeca com "NOME=": atribuicao direta
static int bare_assign(const char *cmd) {
    int i = 0;
    if (!is_alpha(cmd[0])) return 0;
    while (is_alnum(cmd[i])) i++;
    return cmd[i] == '=';
}

int env_shell_command(const char *cmd) {
    const char *a;
    if ((a = word_after(cmd, "set"))) {
        if (!*a) { do_list(""); return 1; }
        int g, l, all; char bad;
        const char *r = take_flags(a, &g, &l, &all, &bad);
        if (bad) { say("set: opcao desconhecida -"); terminal_putchar(bad); terminal_putchar('\n'); return 1; }
        if (!*r) { do_list(a); return 1; }                  // "set -g": lista as globais
        do_assign("set", r, g);
        return 1;
    }
    if ((a = word_after(cmd, "export"))) {
        if (!*a) { do_list("-g"); return 1; }
        char name[ENV_NAME_LEN + 2], val[ENV_VAL_LEN + 2]; int hv;
        if (split_assign(a, name, sizeof name, val, sizeof val, &hv) < 0) { say("export: nome de variavel invalido\n"); return 1; }
        if (hv) { do_assign("export", a, 1); return 1; }
        int rc = env_export(name);                          // so o nome: promove a local
        if (rc == ENV_ENOTFOUND) { const char *v; if (env_where(name, &v) == 2) return 1; }   // ja era global: nada a fazer
        if (rc) err("export", name, rc);
        return 1;
    }
    if ((a = word_after(cmd, "unset"))) { do_unset(a); return 1; }
    if ((a = word_after(cmd, "env")))   { do_env(a); return 1; }
    if (bare_assign(cmd)) { do_assign("set", cmd, 0); return 1; }
    return 0;
}
