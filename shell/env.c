// env.c - variaveis de ambiente (escopo global + local por terminal). Veja env.h.
#include <stdint.h>
#include "env.h"
#include "tty.h"
#include "vfs.h"
#include "kmalloc.h"

// ---- strings (sem libc) --------------------------------------------------------------------
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void scopy(char *d, const char *s, int n) { int i = 0; while (s[i] && i < n - 1) { d[i] = s[i]; i++; } d[i] = 0; }
static int scmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (unsigned char)*a - (unsigned char)*b; }
static int is_alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
static int is_alnum(char c) { return is_alpha(c) || (c >= '0' && c <= '9'); }

const char *env_strerror(int rc) {
    switch (rc) {
    case ENV_EBADNAME:  return "nome invalido (use letras, numeros e _, sem comecar por numero)";
    case ENV_EMEM:      return "sem memoria";
    case ENV_EFULL:     return "variaveis demais nesse escopo";
    case ENV_ELONG:     return "valor longo demais";
    case ENV_ERESERVED: return "nome reservado (variavel embutida)";
    case ENV_ENOTFOUND: return "variavel nao existe";
    }
    return "erro";
}

// ---- tabelas -------------------------------------------------------------------------------
// Cada escopo e um vetor ordenado por nome (busca binaria). O valor fica em memoria propria.
typedef struct { char name[ENV_NAME_LEN + 1]; char *val; } ent_t;
typedef struct { ent_t *e; int n, cap; } scope_t;

static scope_t gl;                  // globais
static scope_t lo[TTY_MAX];         // locais de cada terminal

static scope_t *scope_of(int scope) {
    int t = tty_current();
    if (t < 0 || t >= TTY_MAX) t = 0;
    return scope == ENV_GLOBAL ? &gl : &lo[t];
}

// Acha o nome. Devolve o indice, ou -1 e, em *pos, onde ele entraria.
static int sc_find(const scope_t *s, const char *name, int *pos) {
    int lo_ = 0, hi = s->n - 1;
    while (lo_ <= hi) {
        int mid = (lo_ + hi) / 2;
        int c = scmp(s->e[mid].name, name);
        if (c == 0) return mid;
        if (c < 0) lo_ = mid + 1; else hi = mid - 1;
    }
    if (pos) *pos = lo_;
    return -1;
}

static int sc_put(scope_t *s, const char *name, const char *value) {
    if (!env_valid_name(name)) return ENV_EBADNAME;
    int vl = slen(value);
    if (vl > ENV_VAL_LEN) return ENV_ELONG;
    int pos = 0;
    int idx = sc_find(s, name, &pos);
    char *v = (char *)kmalloc((uint32_t)vl + 1);           // aloca antes: se faltar memoria, o valor antigo fica
    if (!v) return ENV_EMEM;
    for (int i = 0; i <= vl; i++) v[i] = value[i];
    if (idx >= 0) { kfree(s->e[idx].val); s->e[idx].val = v; return 0; }
    if (s->n >= ENV_MAX_VARS) { kfree(v); return ENV_EFULL; }
    if (s->n >= s->cap) {
        int ncap = s->cap ? s->cap * 2 : 8;
        if (ncap > ENV_MAX_VARS) ncap = ENV_MAX_VARS;
        ent_t *ne = (ent_t *)kmalloc((uint32_t)ncap * sizeof(ent_t));
        if (!ne) { kfree(v); return ENV_EMEM; }
        for (int i = 0; i < s->n; i++) ne[i] = s->e[i];
        if (s->e) kfree(s->e);
        s->e = ne; s->cap = ncap;
    }
    for (int i = s->n; i > pos; i--) s->e[i] = s->e[i - 1];
    scopy(s->e[pos].name, name, ENV_NAME_LEN + 1);
    s->e[pos].val = v;
    s->n++;
    return 0;
}

static void sc_del(scope_t *s, int idx) {
    kfree(s->e[idx].val);
    for (int i = idx; i < s->n - 1; i++) s->e[i] = s->e[i + 1];
    s->n--;
}

static void sc_clear(scope_t *s) {
    for (int i = 0; i < s->n; i++) kfree(s->e[i].val);
    if (s->e) kfree(s->e);
    s->e = 0; s->n = s->cap = 0;
}

// ---- variaveis embutidas -------------------------------------------------------------------
static int is_builtin(const char *n) {
    return !scmp(n, "PWD") || !scmp(n, "DRIVE") || !scmp(n, "TTY") || !scmp(n, "TTYNAME");
}

static char bi_buf[96];

static const char *builtin_value(const char *n) {
    if (!scmp(n, "DRIVE")) { bi_buf[0] = vfs_active(); bi_buf[1] = 0; return bi_buf; }
    if (!scmp(n, "PWD")) {
        char cwd[80];
        vfs_getcwd(0, cwd, sizeof cwd);
        bi_buf[0] = vfs_active(); bi_buf[1] = ':';
        scopy(bi_buf + 2, cwd[0] ? cwd : "/", (int)sizeof bi_buf - 2);
        return bi_buf;
    }
    if (!scmp(n, "TTY")) {
        int t = tty_current(), i = 0;
        if (t >= 10) bi_buf[i++] = (char)('0' + t / 10);
        bi_buf[i++] = (char)('0' + t % 10); bi_buf[i] = 0;
        return bi_buf;
    }
    scopy(bi_buf, tty_name(tty_current()), (int)sizeof bi_buf);              // TTYNAME
    return bi_buf;
}

// ---- API -----------------------------------------------------------------------------------
int env_valid_name(const char *name) {
    if (!name || !is_alpha(name[0])) return 0;
    int n = 1;
    while (name[n]) { if (!is_alnum(name[n])) return 0; n++; }
    return n <= ENV_NAME_LEN;
}

int env_where(const char *name, const char **value) {
    if (is_builtin(name)) { if (value) *value = builtin_value(name); return 3; }
    int i = sc_find(scope_of(ENV_LOCAL), name, 0);
    if (i >= 0) { if (value) *value = scope_of(ENV_LOCAL)->e[i].val; return 1; }
    i = sc_find(&gl, name, 0);
    if (i >= 0) { if (value) *value = gl.e[i].val; return 2; }
    return 0;
}

const char *env_get(const char *name) {
    const char *v = "";
    env_where(name, &v);
    return v;
}

static int put_in(scope_t *s, const char *name, const char *value) {
    if (is_builtin(name)) return ENV_ERESERVED;
    return sc_put(s, name, value);
}

int env_set(const char *name, const char *value)        { return put_in(scope_of(ENV_LOCAL), name, value); }
int env_set_global(const char *name, const char *value) { return put_in(&gl, name, value); }

int env_unset(const char *name, int scope) {
    scope_t *s = scope_of(scope);
    int i = sc_find(s, name, 0);
    if (i < 0) return ENV_ENOTFOUND;
    sc_del(s, i);
    return 0;
}

// Local -> global: a variavel passa a valer em todos os terminais
int env_export(const char *name) {
    scope_t *l = scope_of(ENV_LOCAL);
    int i = sc_find(l, name, 0);
    if (i < 0) return ENV_ENOTFOUND;
    char tmp[ENV_VAL_LEN + 1];
    scopy(tmp, l->e[i].val, sizeof tmp);
    int rc = sc_put(&gl, name, tmp);
    if (rc) return rc;
    sc_del(l, i);
    return 0;
}

int env_count(int scope) { return scope_of(scope)->n; }

int env_at(int scope, int i, const char **name, const char **value) {
    scope_t *s = scope_of(scope);
    if (i < 0 || i >= s->n) return -1;
    *name = s->e[i].name; *value = s->e[i].val;
    return 0;
}

void env_free_tty(int n) { if (n >= 0 && n < TTY_MAX) sc_clear(&lo[n]); }

// ---- expansao ------------------------------------------------------------------------------
typedef struct { char *d; int cap, n; } out_t;
static void o_put(out_t *o, char c) { if (o->n < o->cap - 1) o->d[o->n++] = c; }
static void o_str(out_t *o, const char *s) { while (*s) o_put(o, *s++); }

static void expand_to(const char *src, out_t *o, int depth);

// Acha o '}' que fecha a chave aberta em src[0]=='{'. Devolve o indice, ou -1.
static int close_brace(const char *src) {
    int lvl = 0;
    for (int i = 0; src[i]; i++) {
        if (src[i] == '{') lvl++;
        else if (src[i] == '}' && --lvl == 0) return i;
    }
    return -1;
}

// Trata o que vem depois do '$'. Devolve quantos caracteres consumiu (0 = e um $ solto).
static int expand_dollar(const char *s, out_t *o, int depth) {
    if (s[0] == '{') {
        int e = close_brace(s);
        if (e < 0) return 0;
        char inner[ENV_NAME_LEN + ENV_VAL_LEN + 8];
        if (e - 1 >= (int)sizeof inner) return 0;
        for (int i = 1; i < e; i++) inner[i - 1] = s[i];
        inner[e - 1] = 0;
        const char *p = inner;
        int len_op = (*p == '#');
        if (len_op) p++;
        char name[ENV_NAME_LEN + 1]; int ni = 0;
        if (!is_alpha(*p)) return 0;
        while (is_alnum(*p) && ni < ENV_NAME_LEN) name[ni++] = *p++;
        name[ni] = 0;
        const char *val = 0;
        int where = env_where(name, &val);
        int set = where && val && val[0];
        char vbuf[ENV_VAL_LEN + 1]; if (val) scopy(vbuf, val, sizeof vbuf); else vbuf[0] = 0;
        if (len_op) {
            if (*p) return 0;
            char nb[12]; int k = 11; nb[k] = 0; int L = slen(vbuf);
            do { nb[--k] = (char)('0' + L % 10); L /= 10; } while (L);
            o_str(o, nb + k);
            return e + 1;
        }
        if (!*p) { o_str(o, vbuf); return e + 1; }
        if (p[0] == ':' && (p[1] == '-' || p[1] == '+' || p[1] == '=')) {
            char op = p[1];
            if (op == '+') { if (set && depth < 4) expand_to(p + 2, o, depth + 1); }
            else if (set) o_str(o, vbuf);
            else if (depth < 4) {
                char tmp[ENV_VAL_LEN + 1];
                out_t t = { tmp, (int)sizeof tmp, 0 };
                expand_to(p + 2, &t, depth + 1);
                tmp[t.n] = 0;
                if (op == '=') env_set(name, tmp);                 // ${V:=x} tambem grava
                o_str(o, tmp);
            }
            return e + 1;
        }
        return 0;                                                   // operador que a gente nao conhece: deixa como esta
    }
    if (!is_alpha(s[0])) return 0;
    char name[ENV_NAME_LEN + 1]; int ni = 0, k = 0;
    while (is_alnum(s[k])) { if (ni < ENV_NAME_LEN) name[ni++] = s[k]; k++; }
    name[ni] = 0;
    o_str(o, env_get(name));
    return k;
}

static void expand_to(const char *src, out_t *o, int depth) {
    for (int i = 0; src[i]; ) {
        if (src[i] == '\\' && src[i + 1] == '$') { o_put(o, '$'); i += 2; continue; }
        if (src[i] == '$') {
            int used = expand_dollar(src + i + 1, o, depth);
            if (used) { i += 1 + used; continue; }
        }
        o_put(o, src[i++]);
    }
}

void env_expand(const char *src, char *dst, int dst_len) {
    if (dst_len < 1) return;
    out_t o = { dst, dst_len, 0 };
    expand_to(src, &o, 0);
    dst[o.n] = 0;
}

// ---- disco ---------------------------------------------------------------------------------
static const char hexd[] = "0123456789ABCDEF";

static void var_path(char *out, int tty) {
    scopy(out, "C:/.VAR/ENV", 32);
    int n = slen(out);
    if (tty >= 0) out[n++] = hexd[tty & 15];
    scopy(out + n, ".VAR", 32 - n);
}

int env_save(int tty) {
    scope_t *s = (tty < 0) ? &gl : &lo[tty >= TTY_MAX ? 0 : tty];
    uint32_t need = 64;
    for (int i = 0; i < s->n; i++) need += (uint32_t)(slen(s->e[i].name) + slen(s->e[i].val) + 2);
    char *buf = (char *)kmalloc(need);
    if (!buf) return VFS_ENOMEM;
    uint32_t n = 0;
    const char *hd = tty < 0 ? "# FreeRootSDOS - variaveis globais\n" : "# FreeRootSDOS - variaveis locais do terminal\n";
    for (int i = 0; hd[i]; i++) buf[n++] = hd[i];
    for (int i = 0; i < s->n; i++) {
        for (const char *c = s->e[i].name; *c; c++) buf[n++] = *c;
        buf[n++] = '=';
        for (const char *c = s->e[i].val; *c; c++) buf[n++] = *c;
        buf[n++] = '\n';
    }
    vfs_mkdir("C:/.VAR");                                      // se ja existe, tudo bem
    char path[32]; var_path(path, tty);
    int rc = vfs_save(path, buf, n);
    kfree(buf);
    return rc;
}

int env_load(int tty) {
    char path[32]; var_path(path, tty);
    const uint8_t *data; uint32_t size; void *rel;
    int rc = vfs_load(path, &data, &size, &rel);
    if (rc < 0) return rc;
    scope_t *s = (tty < 0) ? &gl : &lo[tty >= TTY_MAX ? 0 : tty];
    int loaded = 0;
    const char *p = (const char *)data;                        // sempre termina em '\0'
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (*p == '\n') { p++; continue; }
        if (*p == '#') { while (*p && *p != '\n') p++; continue; }
        if (*p == '$') p++;                                    // formato antigo: $NOME=valor
        char name[ENV_NAME_LEN + 2]; int ni = 0;
        while (*p && *p != '=' && *p != '\n' && ni < ENV_NAME_LEN + 1) name[ni++] = *p++;
        name[ni] = 0;
        if (*p != '=') { while (*p && *p != '\n') p++; continue; }
        p++;
        char val[ENV_VAL_LEN + 1]; int vi = 0;
        while (*p && *p != '\n' && *p != '\r') { if (vi < ENV_VAL_LEN) val[vi++] = *p; p++; }
        val[vi] = 0;
        if (!is_builtin(name) && sc_put(s, name, val) == 0) loaded++;
        while (*p && *p != '\n') p++;
    }
    vfs_release(rel);
    return loaded;
}

void env_init(void) {
    sc_clear(&gl);
    env_load(-1);
}
