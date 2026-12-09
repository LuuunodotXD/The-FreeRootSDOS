// zipcmd.c - zip / unzip para o shell, sobre o VFS (qualquer unidade).
//   zip [-0..-9] <arq.zip> <itens...>    cria (pastas entram com tudo dentro)
//   unzip [-l] <arq.zip> [pasta]         extrai (ou so lista com -l)
// Guarda data e hora dos arquivos quando a unidade tem (FAT). Metodos: guardado (0) e deflate (8).
#include <stdint.h>
#include "zipcmd.h"
#include "arcpath.h"
#include "inflate.h"
#include "deflate.h"
#include "vfs.h"
#include "terminal.h"
#include "kmalloc.h"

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
static void fail(const char *who, const char *why) { say(who); say(": "); say(why); terminal_putchar('\n'); }

static uint32_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, v); wr16(p + 2, v >> 16); }

// ------------------------------------------------------------------ buffers e saidas
typedef struct { uint8_t *buf; uint32_t len, cap; } mem_t;
static int mem_sink(const uint8_t *d, uint32_t n, void *ud) {
    mem_t *m = (mem_t *)ud;
    if (m->len + n > m->cap) {
        uint32_t cap = m->cap ? m->cap : 4096;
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

// ------------------------------------------------------------------ criar
typedef struct {
    int err; const char *emsg;
    uint32_t pos;                  // bytes ja gravados no .zip
    mem_t cd;                      // diretorio central, montado aos poucos
    uint32_t count;
    int level, verbose;
    uint16_t dosdate, dostime;
} zw_t;

static void zw_put(zw_t *z, const uint8_t *d, uint32_t n) {
    if (z->err || !n) return;
    int rc = vfs_stream_append(d, n);
    if (rc < 0) { z->err = rc; return; }
    z->pos += n;
}

// Grava o cabecalho local + dados e anota a entrada no diretorio central
static void zw_entry(zw_t *z, const char *name, const uint8_t *data, uint32_t size, uint32_t crc,
                     uint32_t csize, int method, int is_dir, uint16_t date, uint16_t time) {
    uint8_t h[46];
    uint32_t nl = (uint32_t)slen(name), off = z->pos;
    if (z->count >= 65535) { z->emsg = "arquivos demais pro zip"; z->err = 1; return; }
    for (int i = 0; i < 30; i++) h[i] = 0;
    wr32(h, 0x04034B50); wr16(h + 4, method ? 20 : 10); wr16(h + 8, method); wr16(h + 10, time); wr16(h + 12, date);
    wr32(h + 14, crc); wr32(h + 18, csize); wr32(h + 22, size); wr16(h + 26, nl);
    zw_put(z, h, 30);
    zw_put(z, (const uint8_t *)name, nl);
    zw_put(z, data, csize);

    for (int i = 0; i < 46; i++) h[i] = 0;
    wr32(h, 0x02014B50); wr16(h + 4, 20); wr16(h + 6, method ? 20 : 10); wr16(h + 10, method);
    wr16(h + 12, time); wr16(h + 14, date); wr32(h + 16, crc); wr32(h + 20, csize); wr32(h + 24, size);
    wr16(h + 28, nl); wr32(h + 38, is_dir ? 0x10 : 0x20); wr32(h + 42, off);
    if (mem_sink(h, 46, &z->cd) || mem_sink((const uint8_t *)name, nl, &z->cd)) { z->err = VFS_ENOMEM; return; }
    z->count++;
}

typedef struct { char (*names)[13]; int n, cap; } dirlist_t;
static int dir_cb(const vfs_ent_t *e, void *ud) {
    dirlist_t *l = (dirlist_t *)ud;
    if (e->name[0] == '.' && (!e->name[1] || (e->name[1] == '.' && !e->name[2]))) return 0;
    if (l->n >= l->cap) return 1;
    scopy(l->names[l->n++], e->name, 13);
    return 0;
}

static void add_item(zw_t *z, const char *path, const char *arc, int depth) {
    if (z->err) return;
    vfs_ent_t e;
    int rc = vfs_stat(path, &e);
    if (rc < 0) { z->err = rc; return; }
    uint16_t date = e.date ? e.date : 0x21, time = e.date ? e.time : 0;     // 0x21 = 01/01/1980

    if (!e.is_dir) {
        const uint8_t *data; uint32_t size; void *rel;
        rc = vfs_load(path, &data, &size, &rel);
        if (rc < 0) { z->err = rc; return; }
        if (slen(arc) > 250) { vfs_release(rel); z->emsg = "nome comprido demais"; z->err = 1; return; }
        uint32_t crc = crc32_update(0, data, size);
        mem_t out = { 0, 0, 0 };
        int method = 8;
        uint32_t clen = 0;
        int r = size ? deflate_raw(data, size, z->level, mem_sink, &out, &clen) : 0;
        if (r == INF_ESINK) r = INF_ENOMEM;
        if (r) { vfs_release(rel); if (out.buf) kfree(out.buf); z->emsg = inflate_strerror(r); z->err = 1; return; }
        if (!size || z->level == 0 || clen >= size) method = 0;           // nao compensou: guarda sem compactar
        if (z->verbose) { say(method ? "deflate " : "guardado "); say(arc); terminal_putchar('\n'); }
        if (method) zw_entry(z, arc, out.buf, size, crc, clen, 8, 0, date, time);
        else zw_entry(z, arc, data, size, crc, size, 0, 0, date, time);
        if (out.buf) kfree(out.buf);
        vfs_release(rel);
        return;
    }
    if (depth > 12 || slen(arc) > 120 || slen(path) > 110) { z->emsg = "pastas fundas demais"; z->err = 1; return; }
    char an[130];
    scopy(an, arc, 128);
    int al = slen(an);
    if (al && an[al - 1] != '/') { an[al++] = '/'; an[al] = 0; }
    if (z->verbose) { say("pasta   "); say(an); terminal_putchar('\n'); }
    zw_entry(z, an, 0, 0, 0, 0, 0, 1, date, time);

    dirlist_t l;
    l.cap = 128; l.n = 0;
    l.names = (char (*)[13])kmalloc(l.cap * 13);
    if (!l.names) { z->err = VFS_ENOMEM; return; }
    rc = vfs_listdir(path, dir_cb, &l);
    if (rc < 0) { kfree(l.names); z->err = rc; return; }
    if (l.n >= l.cap) { kfree(l.names); z->emsg = "pasta com arquivos demais"; z->err = 1; return; }
    for (int i = 0; i < l.n && !z->err; i++) {
        char p2[128], a2[130];
        int pl = slen(path);
        scopy(p2, path, 100);
        if (pl && p2[pl - 1] != '/' && p2[pl - 1] != ':') { p2[pl++] = '/'; p2[pl] = 0; }
        scopy(p2 + pl, l.names[i], 20);
        scopy(a2, an, 100);
        scopy(a2 + slen(a2), l.names[i], 20);
        add_item(z, p2, a2, depth + 1);
    }
    kfree(l.names);
}

static void do_zip(const char *arg) {
    char tok[128], arq[128];
    int level = 6, verbose = 1;
    arq[0] = 0;
    while (*arg) {
        arg = next_word(arg, tok, sizeof tok);
        if (tok[0] == '-' && tok[1] >= '0' && tok[1] <= '9' && !tok[2]) { level = tok[1] - '0'; continue; }
        if (tok[0] == '-' && tok[1] == 'q' && !tok[2]) { verbose = 0; continue; }
        scopy(arq, tok, sizeof arq);
        break;
    }
    if (!arq[0] || !*arg) { say("Uso: zip [-0..-9] [-q] <arquivo.zip> <arquivos ou pastas...>\n"); return; }

    int rc = vfs_stream_begin(arq);
    if (rc < 0) { fail("zip", vfs_strerror(rc)); return; }
    zw_t z;
    z.err = 0; z.emsg = 0; z.pos = 0; z.cd.buf = 0; z.cd.len = z.cd.cap = 0; z.count = 0;
    z.level = level; z.verbose = verbose; z.dosdate = 0; z.dostime = 0;

    while (*arg && !z.err) {
        char item[128];
        arg = next_word(arg, item, sizeof item);
        const char *a = item;
        if (a[0] && a[1] == ':') a += 2;
        while (a[0] == '/' || (a[0] == '.' && a[1] == '/')) a += (a[0] == '/') ? 1 : 2;
        if (!*a || (a[0] == '.' && !a[1])) { z.emsg = "use o nome da pasta, nao '.'"; z.err = 1; break; }
        add_item(&z, item, a, 0);
    }
    if (!z.err) {
        uint32_t cdoff = z.pos, cdlen = z.cd.len;
        zw_put(&z, z.cd.buf, z.cd.len);
        uint8_t e[22];
        for (int i = 0; i < 22; i++) e[i] = 0;
        wr32(e, 0x06054B50); wr16(e + 8, z.count); wr16(e + 10, z.count); wr32(e + 12, cdlen); wr32(e + 16, cdoff);
        zw_put(&z, e, 22);
    }
    if (z.cd.buf) kfree(z.cd.buf);
    if (z.err) {
        vfs_stream_abort();
        if (z.emsg) fail("zip", z.emsg); else fail("zip", vfs_strerror(z.err));
        return;
    }
    uint32_t total = z.pos;
    rc = vfs_stream_end();
    if (rc < 0) { fail("zip", vfs_strerror(rc)); return; }
    say(arq); say(" criado ("); say_num(z.count); say(z.count == 1 ? " item, " : " itens, "); say_num(total); say(" bytes)\n");
}

// ------------------------------------------------------------------ extrair / listar
typedef struct { uint32_t crc, bytes; int err; } xctx_t;

static int x_sink(const uint8_t *b, uint32_t n, void *ud) {
    xctx_t *x = (xctx_t *)ud;
    x->crc = crc32_update(x->crc, b, n);
    x->bytes += n;
    int rc = vfs_stream_append(b, n);
    if (rc < 0) { x->err = rc; return 1; }
    return 0;
}

static void do_unzip(const char *arg) {
    char tok[128], arq[128], dest[100];
    int list = 0;
    arq[0] = dest[0] = 0;
    while (*arg) {
        arg = next_word(arg, tok, sizeof tok);
        if (tok[0] == '-' && tok[1] == 'l' && !tok[2]) list = 1;
        else if (!arq[0]) scopy(arq, tok, sizeof arq);
        else if (!dest[0]) scopy(dest, tok, sizeof dest);
    }
    if (!arq[0]) { say("Uso: unzip [-l] <arquivo.zip> [pasta de destino]\n"); return; }

    const uint8_t *d; uint32_t size; void *rel;
    int rc = vfs_load(arq, &d, &size, &rel);
    if (rc < 0) { fail("unzip", vfs_strerror(rc)); return; }

    // acha o fim do diretorio central, procurando de tras pra frente (pode ter comentario no final)
    int64_t e = -1;
    if (size >= 22) {
        uint32_t lo = size > 22 + 65535 ? size - 22 - 65535 : 0;
        for (uint32_t i = size - 22 + 1; i-- > lo;) if (rd32(d + i) == 0x06054B50) { e = i; break; }
    }
    if (e < 0) { vfs_release(rel); fail("unzip", "nao e um arquivo zip"); return; }
    uint32_t count = rd16(d + e + 10), cdlen = rd32(d + e + 12), cdoff = rd32(d + e + 16);
    if (cdoff > size || cdlen > size - cdoff) { vfs_release(rel); fail("unzip", "diretorio do zip danificado"); return; }

    static apath_t ap;
    char *zz = (char *)&ap;
    for (uint32_t i = 0; i < sizeof ap; i++) zz[i] = 0;
    if (!list && dest[0]) {
        scopy(ap.dest, dest, sizeof ap.dest);
        int dl = slen(ap.dest);
        while (dl > 1 && ap.dest[dl - 1] == '/') ap.dest[--dl] = 0;
        rc = apath_ensure_dest(ap.dest);
        if (rc < 0) { vfs_release(rel); fail("unzip", vfs_strerror(rc)); return; }
    }

    uint32_t p = cdoff, end = cdoff + cdlen, nfiles = 0, ndirs = 0, nbad = 0, tot = 0;
    int fatal = 0;
    for (uint32_t k = 0; k < count && !fatal; k++) {
        if (end - p < 46 || rd32(d + p) != 0x02014B50) { fail("unzip", "diretorio do zip danificado"); fatal = 1; break; }
        uint32_t flags = rd16(d + p + 8), method = rd16(d + p + 10), crc = rd32(d + p + 16);
        uint32_t csize = rd32(d + p + 20), usize = rd32(d + p + 24);
        uint32_t nl = rd16(d + p + 28), el = rd16(d + p + 30), cl = rd16(d + p + 32), lho = rd32(d + p + 42);
        if (end - p - 46 < nl + el + cl || nl > 250) { fail("unzip", "diretorio do zip danificado"); fatal = 1; break; }
        char name[256];
        for (uint32_t i = 0; i < nl; i++) { char c = (char)d[p + 46 + i]; name[i] = c == '\\' ? '/' : c; }
        name[nl] = 0;
        p += 46 + nl + el + cl;
        int is_dir = nl && name[nl - 1] == '/';

        if (list) {
            say("  "); say_num(usize); say("\t"); say(name); terminal_putchar('\n');
            if (is_dir) ndirs++; else { nfiles++; tot += usize; }
            continue;
        }
        char path[128];
        if (apath_make(&ap, name, path, sizeof path)) { fail("unzip", ap.emsg); nbad++; continue; }
        if (apath_parents(&ap, path, is_dir)) { fail("unzip", vfs_strerror(ap.verr)); fatal = 1; break; }
        if (is_dir) { ndirs++; continue; }

        if (flags & 1) { say(name); say(": arquivo criptografado, nao suportado\n"); nbad++; continue; }
        if (method != 0 && method != 8) { say(name); say(": metodo de compressao nao suportado\n"); nbad++; continue; }
        if (csize == 0xFFFFFFFFu || usize == 0xFFFFFFFFu) { say(name); say(": zip64 nao suportado\n"); nbad++; continue; }
        if (lho > size || size - lho < 30 || rd32(d + lho) != 0x04034B50) { say(name); say(": cabecalho local danificado\n"); nbad++; continue; }
        uint32_t ds = lho + 30 + rd16(d + lho + 26) + rd16(d + lho + 28);
        if (ds > size || size - ds < csize) { say(name); say(": dados cortados\n"); nbad++; continue; }

        rc = vfs_stream_begin(path);
        if (rc < 0) { fail("unzip", vfs_strerror(rc)); fatal = 1; break; }
        xctx_t x = { 0, 0, 0 };
        int r = 0;
        if (method == 0) {
            if (x_sink(d + ds, csize, &x)) r = INF_ESINK;
        } else {
            uint32_t ol, used;
            r = inflate_stream(d + ds, csize, x_sink, &x, &ol, &used);
        }
        if (r == INF_ESINK) { vfs_stream_abort(); fail("unzip", vfs_strerror(x.err)); fatal = 1; break; }
        if (r || x.crc != crc || x.bytes != usize) {
            vfs_stream_abort();
            say(name); say(": "); say(r ? inflate_strerror(r) : "CRC ou tamanho nao bate (arquivo danificado)"); terminal_putchar('\n');
            nbad++;
            continue;
        }
        rc = vfs_stream_end();
        if (rc < 0) { fail("unzip", vfs_strerror(rc)); fatal = 1; break; }
        nfiles++; tot += usize;
        say("extraido: "); say(path); terminal_putchar('\n');
    }
    vfs_release(rel);
    if (fatal) return;
    say_num(nfiles); say(nfiles == 1 ? " arquivo" : " arquivos");
    if (ndirs) { say(", "); say_num(ndirs); say(ndirs == 1 ? " pasta" : " pastas"); }
    say(" ("); say_num(tot); say(list ? " bytes no zip)" : " bytes)");
    if (ap.adjusted) { say(", "); say_num(ap.adjusted); say(" nomes encurtados pra 8.3"); }
    if (nbad) { say(", "); say_num(nbad); say(" com problema"); }
    say("\n");
}

int zip_shell_command(const char *cmd) {
    const char *a;
    if ((a = word_after(cmd, "zip")))   { do_zip(a);   return 1; }
    if ((a = word_after(cmd, "unzip"))) { do_unzip(a); return 1; }
    return 0;
}
