// tarcmd.c - tar para o shell (formato ustar), sobre o VFS: funciona em qualquer unidade.
//   tar c[v] <arq.tar|arq.tgz|arq.tar.gz> <itens...>    cria (pastas entram com tudo dentro)
//   tar t    <arq>                                      lista
//   tar x[v] <arq> [pasta]                              extrai (descompacta .gz sozinho)
// Nomes que nao cabem em 8.3 sao encurtados na extracao (o aviso mostra quantos).
#include <stdint.h>
#include "tarcmd.h"
#include "arcpath.h"
#include "inflate.h"
#include "deflate.h"
#include "vfs.h"
#include "terminal.h"
#include "kmalloc.h"

#define BLK 512

static int ieq(char a, char b) {
    if (a >= 'A' && a <= 'Z') a += 32;
    if (b >= 'A' && b <= 'Z') b += 32;
    return a == b;
}
static const char *word_after(const char *cmd, const char *p) {
    while (*p) { if (!ieq(*cmd++, *p++)) return 0; }
    if (*cmd && *cmd != ' ') return 0;
    while (*cmd == ' ') cmd++;
    return cmd;
}
static const char *next_word(const char *s, char *out, int n) {
    int i = 0;
    while (*s == ' ') s++;
    while (*s && *s != ' ') { if (i < n - 1) out[i++] = *s; s++; }
    out[i] = 0;
    while (*s == ' ') s++;
    return s;
}
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void scopy(char *d, const char *s, int n) { int i = 0; while (s[i] && i < n - 1) { d[i] = s[i]; i++; } d[i] = 0; }
static void say(const char *s) { terminal_writestring(s); }
static void say_num(uint32_t v) {
    char b[12]; int i = 11;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    terminal_writestring(b + i);
}
static void fail(const char *why) { say("tar: "); say(why); terminal_putchar('\n'); }
static void fail_vfs(int rc) { fail(vfs_strerror(rc)); }
static const char *base_of(const char *p) {
    const char *b = p;
    for (; *p; p++) if (*p == '/' || *p == ':') b = p + 1;
    return b;
}
static int ends_with(const char *s, const char *suf) {
    int a = slen(s), b = slen(suf);
    if (b > a) return 0;
    for (int i = 0; i < b; i++) if (!ieq(s[a - b + i], suf[i])) return 0;
    return 1;
}

// ------------------------------------------------------------------ escrita (criar)
typedef struct {
    inf_sink_fn out; void *ud;     // pra onde vai o tar
    uint32_t total;
    int err;                       // codigo vfs (<0) ou 1 se falhou fora do vfs
    const char *emsg;
    int verbose;
} tw_t;

static void tw_put(tw_t *t, const uint8_t *d, uint32_t n) {
    if (t->err || !n) return;
    if (t->out(d, n, t->ud)) { if (!t->err) t->err = VFS_EIO; return; }
    t->total += n;
}

static void put_octal(uint8_t *f, int width, uint32_t v) {    // width inclui o '\0' no fim
    for (int i = width - 2; i >= 0; i--) { f[i] = (uint8_t)('0' + (v & 7)); v >>= 3; }
    f[width - 1] = 0;
}

// Monta e grava o cabecalho de um item. name ja sem "X:" e sem "/" na frente; pasta termina com '/'.
static int tw_header(tw_t *t, const char *name, uint32_t size, int is_dir) {
    uint8_t h[BLK];
    for (int i = 0; i < BLK; i++) h[i] = 0;
    int n = slen(name), split = -1;
    if (n > 100) {                                  // tenta separar em prefixo (ate 155) + nome (ate 100)
        for (int i = 0; i < n; i++) if (name[i] == '/' && i <= 155 && n - i - 1 <= 100 && n - i - 1 > 0) split = i;
        if (split < 0) { t->emsg = "nome comprido demais pro tar"; t->err = 1; return -1; }
    }
    if (split < 0) { for (int i = 0; i < n; i++) h[i] = (uint8_t)name[i]; }
    else {
        for (int i = 0; i < split; i++) h[345 + i] = (uint8_t)name[i];
        for (int i = split + 1; i < n; i++) h[i - split - 1] = (uint8_t)name[i];
    }
    put_octal(h + 100, 8, is_dir ? 0755 : 0644);
    put_octal(h + 108, 8, 0);
    put_octal(h + 116, 8, 0);
    put_octal(h + 124, 12, size);
    put_octal(h + 136, 12, 0);
    for (int i = 148; i < 156; i++) h[i] = ' ';
    h[156] = is_dir ? '5' : '0';
    h[257] = 'u'; h[258] = 's'; h[259] = 't'; h[260] = 'a'; h[261] = 'r'; h[262] = 0; h[263] = '0'; h[264] = '0';
    uint32_t sum = 0;
    for (int i = 0; i < BLK; i++) sum += h[i];
    put_octal(h + 148, 7, sum);
    h[155] = ' ';
    tw_put(t, h, BLK);
    return t->err ? -1 : 0;
}

static void tw_pad(tw_t *t, uint32_t size) {
    static const uint8_t z[BLK];
    uint32_t pad = (BLK - (size & (BLK - 1))) & (BLK - 1);
    tw_put(t, z, pad);
}

typedef struct { char (*names)[13]; int n, cap; } dirlist_t;
static int dir_cb(const vfs_ent_t *e, void *ud) {
    dirlist_t *l = (dirlist_t *)ud;
    if (e->name[0] == '.' && (!e->name[1] || (e->name[1] == '.' && !e->name[2]))) return 0;
    if (l->n >= l->cap) return 1;
    scopy(l->names[l->n++], e->name, 13);
    return 0;
}

// Poe um item (arquivo ou pasta inteira) no tar. 'arc' e o nome dentro do arquivo.
static void add_item(tw_t *t, const char *path, const char *arc, int depth) {
    if (t->err) return;
    vfs_ent_t e;
    int rc = vfs_stat(path, &e);
    if (rc < 0) { t->err = rc; return; }
    if (!e.is_dir) {
        const uint8_t *data; uint32_t size; void *rel;
        rc = vfs_load(path, &data, &size, &rel);
        if (rc < 0) { t->err = rc; return; }
        if (t->verbose) { say("a "); say(arc); terminal_putchar('\n'); }
        if (tw_header(t, arc, size, 0) == 0) { tw_put(t, data, size); tw_pad(t, size); }
        vfs_release(rel);
        return;
    }
    if (depth > 12 || slen(arc) > 120 || slen(path) > 110) { t->emsg = "pastas fundas demais"; t->err = 1; return; }
    char an[130];
    scopy(an, arc, 128);
    int al = slen(an);
    if (al && an[al - 1] != '/') { an[al++] = '/'; an[al] = 0; }
    if (al) {
        if (t->verbose) { say("a "); say(an); terminal_putchar('\n'); }
        if (tw_header(t, an, 0, 1)) return;
    }
    dirlist_t l;
    l.cap = 128; l.n = 0;
    l.names = (char (*)[13])kmalloc(l.cap * 13);
    if (!l.names) { t->err = VFS_ENOMEM; return; }
    rc = vfs_listdir(path, dir_cb, &l);
    if (rc < 0) { kfree(l.names); t->err = rc; return; }
    if (l.n >= l.cap) { kfree(l.names); t->emsg = "pasta com arquivos demais"; t->err = 1; return; }
    for (int i = 0; i < l.n && !t->err; i++) {
        char p2[128], a2[130];
        int pl = slen(path);
        scopy(p2, path, 100);
        if (pl && p2[pl - 1] != '/' && p2[pl - 1] != ':') { p2[pl++] = '/'; p2[pl] = 0; }
        scopy(p2 + pl, l.names[i], 20);
        scopy(a2, an, 100);
        scopy(a2 + slen(a2), l.names[i], 20);
        add_item(t, p2, a2, depth + 1);
    }
    kfree(l.names);
}

// saida direta no arquivo (tar puro) ou acumulada em RAM (vai ser comprimida)
typedef struct { uint8_t *buf; uint32_t len, cap; } mem_t;
static int mem_sink(const uint8_t *d, uint32_t n, void *ud) {
    mem_t *m = (mem_t *)ud;
    if (m->len + n > m->cap) {
        uint32_t cap = m->cap ? m->cap : 16384;
        while (cap < m->len + n) cap *= 2;
        uint8_t *p = (uint8_t *)kmalloc(cap);
        if (!p) return 1;
        for (uint32_t i = 0; i < m->len; i++) p[i] = m->buf[i];
        if (m->buf) kfree(m->buf);
        m->buf = p; m->cap = cap;
    }
    for (uint32_t i = 0; i < n; i++) m->buf[m->len + i] = d[i];
    m->len += n;
    return 0;
}
static int file_sink(const uint8_t *d, uint32_t n, void *ud) {
    int *err = (int *)ud;
    int rc = vfs_stream_append(d, n);
    if (rc < 0) { *err = rc; return 1; }
    return 0;
}

static void do_create(int verbose, const char *arg) {
    char arq[128];
    arg = next_word(arg, arq, sizeof arq);
    if (!arq[0] || !*arg) { say("Uso: tar c[v] <arquivo.tar|.tgz|.tar.gz> <arquivos ou pastas...>\n"); return; }
    int gz = ends_with(arq, ".gz") || ends_with(arq, ".tgz");

    int rc = vfs_stream_begin(arq);
    if (rc < 0) { fail_vfs(rc); return; }
    int ferr = 0;
    mem_t mem = { 0, 0, 0 };
    tw_t t;
    t.out = gz ? mem_sink : file_sink; t.ud = gz ? (void *)&mem : (void *)&ferr;
    t.total = 0; t.err = 0; t.emsg = 0; t.verbose = verbose;

    while (*arg && !t.err) {
        char item[128];
        arg = next_word(arg, item, sizeof item);
        const char *a = item;
        if (a[0] && a[1] == ':') a += 2;                // tira "X:"
        while (a[0] == '/' || (a[0] == '.' && a[1] == '/')) a += (a[0] == '/') ? 1 : 2;
        if (!*a || (a[0] == '.' && !a[1])) { t.emsg = "use o nome da pasta, nao '.'"; t.err = 1; break; }
        add_item(&t, item, a, 0);
    }
    uint8_t z[BLK];
    for (int i = 0; i < BLK; i++) z[i] = 0;
    if (!t.err) { tw_put(&t, z, BLK); tw_put(&t, z, BLK); }       // fim do tar: dois blocos zerados

    uint32_t outlen = t.total;
    int gzrc = 0;
    if (!t.err && gz) {
        char nm[40];
        scopy(nm, base_of(arq), 36);
        int l = slen(nm);
        if (ends_with(nm, ".gz")) nm[l - 3] = 0;
        else if (ends_with(nm, ".tgz")) { nm[l - 3] = 't'; nm[l - 2] = 'a'; nm[l - 1] = 'r'; }
        say("Comprimindo...\n");
        gzrc = gzip_compress(mem.buf, mem.len, 6, nm, file_sink, &ferr, &outlen);
    }
    if (mem.buf) kfree(mem.buf);

    if (t.err || gzrc) {
        vfs_stream_abort();
        if (gzrc == INF_ESINK || (t.err == VFS_EIO && ferr)) fail_vfs(ferr);
        else if (gzrc) fail(inflate_strerror(gzrc));
        else if (t.emsg) fail(t.emsg);
        else fail_vfs(t.err);
        return;
    }
    rc = vfs_stream_end();
    if (rc < 0) { fail_vfs(rc); return; }
    say(arq); say(" criado ("); say_num(outlen); say(" bytes)\n");
}

// ------------------------------------------------------------------ leitura (listar / extrair)
enum { S_HDR, S_DATA, S_PAD, S_END };

typedef struct {
    int extract, verbose;
    int state;
    uint8_t hdr[BLK]; uint32_t fill;
    uint32_t remain, pad;
    int cur_out;                   // tem arquivo aberto no vfs
    int collecting;                // lendo o nome longo (tipo 'L')
    char longname[260]; uint32_t lnlen; int have_long;
    apath_t ap;                    // destino, 8.3 e pastas
    int files, dirs;
    const char *emsg; int verr;
} tx_t;

static uint32_t parse_num(const uint8_t *f, int n) {
    uint32_t v = 0;
    if (f[0] & 0x80) { for (int i = 1; i < n; i++) v = (v << 8) | f[i]; return v; }   // base 256 (GNU)
    int i = 0;
    while (i < n && (f[i] == ' ' || f[i] == 0)) i++;
    for (; i < n && f[i] >= '0' && f[i] <= '7'; i++) v = (v << 3) | (f[i] - '0');
    return v;
}

static int handle_header(tx_t *x) {
    const uint8_t *h = x->hdr;
    int zero = 1;
    for (int i = 0; i < BLK; i++) if (h[i]) { zero = 0; break; }
    if (zero) { x->state = S_END; return 0; }
    uint32_t want = parse_num(h + 148, 8), sum = 0;
    for (int i = 0; i < BLK; i++) sum += (i >= 148 && i < 156) ? ' ' : h[i];
    if (sum != want) { x->emsg = "cabecalho tar invalido (nao e um tar?)"; return -1; }

    uint32_t size = parse_num(h + 124, 12);
    char type = (char)h[156];
    char name[300];
    int o = 0;
    if (x->have_long) { scopy(name, x->longname, 299); x->have_long = 0; }
    else {
        if (h[257] == 'u' && h[345]) { for (int i = 0; i < 155 && h[345 + i]; i++) name[o++] = (char)h[345 + i]; name[o++] = '/'; }
        for (int i = 0; i < 100 && h[i]; i++) name[o++] = (char)h[i];
        name[o] = 0;
    }
    x->pad = (BLK - (size & (BLK - 1))) & (BLK - 1);

    if (type == 'L') {                              // nome longo do GNU tar: o nome vem nos dados
        x->collecting = 1; x->lnlen = 0; x->remain = size;
        x->state = size ? S_DATA : S_HDR;
        return 0;
    }
    int is_dir = (type == '5') || (name[0] && name[slen(name) - 1] == '/');
    int is_file = (type == '0' || type == 0 || type == '7') && !is_dir;

    if (!x->extract) {
        if (is_dir || is_file) {
            if (x->verbose) { say("  "); say_num(is_dir ? 0 : size); say("\t"); }
            say(name); terminal_putchar('\n');
            if (is_dir) x->dirs++; else x->files++;
        }
        x->remain = size; x->state = size ? S_DATA : S_HDR;
        return 0;
    }
    if (!is_dir && !is_file) { x->remain = size; x->state = size ? S_DATA : S_HDR; return 0; }   // links, pax etc: pula

    char path[128];
    if (apath_make(&x->ap, name, path, sizeof path)) { x->emsg = x->ap.emsg; return -1; }
    if (apath_parents(&x->ap, path, is_dir)) { x->verr = x->ap.verr; return -2; }
    if (is_dir) { x->dirs++; x->remain = 0; x->state = S_HDR; return 0; }
    int rc = vfs_stream_begin(path);
    if (rc < 0) { x->verr = rc; return -2; }
    x->cur_out = 1;
    if (x->verbose) { say("x "); say(path); terminal_putchar('\n'); }
    x->files++;
    x->remain = size;
    if (size == 0) { x->cur_out = 0; rc = vfs_stream_end(); if (rc < 0) { x->verr = rc; return -2; } x->state = S_PAD; x->pad = 0; x->state = S_HDR; }
    else x->state = S_DATA;
    return 0;
}

static int tar_sink(const uint8_t *buf, uint32_t n, void *ud) {
    tx_t *x = (tx_t *)ud;
    while (n) {
        if (x->state == S_END) return 0;
        if (x->state == S_HDR) {
            uint32_t k = BLK - x->fill; if (k > n) k = n;
            for (uint32_t i = 0; i < k; i++) x->hdr[x->fill + i] = buf[i];
            x->fill += k; buf += k; n -= k;
            if (x->fill == BLK) {
                x->fill = 0;
                int r = handle_header(x);
                if (r) return 1;
            }
        } else if (x->state == S_DATA) {
            uint32_t k = x->remain < n ? x->remain : n;
            if (x->collecting) {
                for (uint32_t i = 0; i < k && x->lnlen < 255; i++) x->longname[x->lnlen++] = (char)buf[i];
            } else if (x->cur_out) {
                int rc = vfs_stream_append(buf, k);
                if (rc < 0) { x->verr = rc; return 1; }
            }
            x->remain -= k; buf += k; n -= k;
            if (x->remain == 0) {
                if (x->collecting) { x->longname[x->lnlen] = 0; x->collecting = 0; x->have_long = 1; }
                if (x->cur_out) {
                    x->cur_out = 0;
                    int rc = vfs_stream_end();
                    if (rc < 0) { x->verr = rc; return 1; }
                }
                x->state = x->pad ? S_PAD : S_HDR;
            }
        } else {                                    // S_PAD
            uint32_t k = x->pad < n ? x->pad : n;
            x->pad -= k; buf += k; n -= k;
            if (!x->pad) x->state = S_HDR;
        }
    }
    return 0;
}

static void do_read(int extract, int verbose, const char *arg) {
    char arq[128], dest[100];
    arg = next_word(arg, arq, sizeof arq);
    next_word(arg, dest, sizeof dest);
    if (!arq[0]) { say(extract ? "Uso: tar x[v] <arquivo> [pasta de destino]\n" : "Uso: tar t <arquivo>\n"); return; }

    const uint8_t *data; uint32_t size; void *rel;
    int rc = vfs_load(arq, &data, &size, &rel);
    if (rc < 0) { fail_vfs(rc); return; }

    static tx_t x;                                  // grande demais pra pilha
    char *z = (char *)&x;
    for (uint32_t i = 0; i < sizeof x; i++) z[i] = 0;
    x.extract = extract; x.verbose = verbose; x.state = S_HDR;
    if (extract && dest[0]) {
        scopy(x.ap.dest, dest, sizeof x.ap.dest);
        int dl = slen(x.ap.dest);
        while (dl > 1 && x.ap.dest[dl - 1] == '/') x.ap.dest[--dl] = 0;
        rc = apath_ensure_dest(x.ap.dest);
        if (rc < 0) { vfs_release(rel); fail_vfs(rc); return; }
    }

    int r = 0;
    uint32_t outlen;
    if (size >= 2 && data[0] == 0x1F && data[1] == 0x8B) r = gunzip_stream(data, size, tar_sink, &x, &outlen);
    else r = tar_sink(data, size, &x) ? INF_ESINK : 0;
    vfs_release(rel);

    if (x.cur_out) vfs_stream_abort();
    if (r) {
        if (x.emsg) fail(x.emsg);
        else if (x.verr) fail_vfs(x.verr);
        else fail(inflate_strerror(r));
        return;
    }
    if (x.state != S_HDR && x.state != S_END) { fail("arquivo tar cortado no meio"); return; }
    if (x.state == S_HDR && x.fill) { fail("arquivo tar cortado no meio"); return; }
    say_num(x.files); say(x.files == 1 ? " arquivo" : " arquivos");
    if (x.dirs) { say(", "); say_num(x.dirs); say(x.dirs == 1 ? " pasta" : " pastas"); }
    say(extract ? " extraidos" : " no tar");
    if (x.ap.adjusted) { say(" ("); say_num(x.ap.adjusted); say(" nomes encurtados pra 8.3)"); }
    say("\n");
}

int tar_shell_command(const char *cmd) {
    const char *a = word_after(cmd, "tar");
    if (!a) return 0;
    char mode[16];
    a = next_word(a, mode, sizeof mode);
    int c = 0, t = 0, x = 0, v = 0;
    for (int i = 0; mode[i]; i++) {
        if (mode[i] == 'c') c = 1; else if (mode[i] == 't') t = 1; else if (mode[i] == 'x') x = 1; else if (mode[i] == 'v') v = 1;
    }
    if (c + t + x != 1) { say("Uso: tar c|t|x[v] <arquivo> ...   (c = criar, t = listar, x = extrair)\n"); return 1; }
    if (c) do_create(v, a); else do_read(x, v, a);
    return 1;
}
