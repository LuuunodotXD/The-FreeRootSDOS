// filecmd.c - find, du e as somas de verificacao (crc32, md5sum, sha256sum).
#include <stdint.h>
#include "filecmd.h"
#include "pipecmd.h"
#include "inflate.h"
#include "crypto.h"
#include "terminal.h"
#include "vfs.h"
#include "kmalloc.h"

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

// ---- pastas -------------------------------------------------------------------------------
#define MAX_ENTRIES 128

typedef struct { vfs_ent_t *v; int n; } lst_t;
static int list_cb(const vfs_ent_t *e, void *ud) {
    lst_t *l = (lst_t *)ud;
    if (e->name[0] == '.' && (!e->name[1] || (e->name[1] == '.' && !e->name[2]))) return 0;
    if (l->n >= MAX_ENTRIES) return 1;
    l->v[l->n++] = *e;
    return 0;
}

int fs_list(const char *path, vfs_ent_t **out) {
    lst_t l;
    l.v = (vfs_ent_t *)kmalloc(MAX_ENTRIES * sizeof(vfs_ent_t));
    l.n = 0;
    if (!l.v) return VFS_ENOMEM;
    int rc = vfs_listdir(path, list_cb, &l);
    if (rc < 0) { kfree(l.v); return rc; }
    *out = l.v;
    return l.n;
}

static void join(char *out, int n, const char *root, const char *name) {
    int i = 0;
    for (; root[i] && i < n - 2; i++) out[i] = root[i];
    if (i && out[i - 1] != '/' && out[i - 1] != ':') out[i++] = '/';
    for (int k = 0; name[k] && i < n - 1; k++) out[i++] = name[k];
    out[i] = 0;
}

static int walk(const char *root, fs_walk_fn cb, void *ud, int depth, int *stop) {
    if (depth > 12) return 0;
    vfs_ent_t *v;
    int n = fs_list(root, &v);
    if (n < 0) return n;
    for (int i = 0; i < n && !*stop; i++) {
        char path[128];
        join(path, sizeof path, root, v[i].name);
        if (cb(path, &v[i], ud)) { *stop = 1; break; }
        if (v[i].is_dir) walk(path, cb, ud, depth + 1, stop);
    }
    kfree(v);
    return 0;
}

int fs_walk(const char *root, fs_walk_fn cb, void *ud) {
    int stop = 0;
    return walk(root, cb, ud, 0, &stop);
}

int wild_match(const char *p, const char *s) {
    while (*p) {
        if (*p == '*') {
            while (*p == '*') p++;
            if (!*p) return 1;
            for (; *s; s++) if (wild_match(p, s)) return 1;
            return 0;
        }
        if (!*s) return 0;
        if (*p != '?' && lower(*p) != lower(*s)) return 0;
        p++; s++;
    }
    return *s == 0;
}

// ---- find ----------------------------------------------------------------------------------
typedef struct { const char *pat; char type; int count; } find_t;

static const char *base_of(const char *p) {
    const char *b = p;
    for (; *p; p++) if (*p == '/' || *p == ':') b = p + 1;
    return b;
}

static int find_cb(const char *path, const vfs_ent_t *e, void *ud) {
    find_t *f = (find_t *)ud;
    if (f->type == 'f' && e->is_dir) return 0;
    if (f->type == 'd' && !e->is_dir) return 0;
    if (f->pat && !wild_match(f->pat, base_of(path))) return 0;
    say(path); if (e->is_dir) say("/"); terminal_putchar('\n');
    f->count++;
    return 0;
}

static void do_find(const char *arg) {
    char tok[128], root[128], pat[64];
    root[0] = 0; pat[0] = 0;
    char type = 0;
    while (*arg) {
        arg = next_word(arg, tok, sizeof tok);
        if (!tok[0]) break;
        if (!slen(tok)) continue;
        if (tok[0] == '-' && tok[1] == 'n' && tok[2] == 'a') {                 // -name padrao
            arg = next_word(arg, pat, sizeof pat);
        } else if (tok[0] == '-' && tok[1] == 't') {                          // -type f|d
            char t[4]; arg = next_word(arg, t, sizeof t);
            if (t[0] == 'f' || t[0] == 'd') type = t[0];
            else { say("Uso: find [pasta] [-name padrao] [-type f|d]\n"); return; }
        } else if (tok[0] == '-') {
            say("Uso: find [pasta] [-name padrao] [-type f|d]\n"); return;
        } else if (!root[0]) {
            int i = 0; while (tok[i]) { root[i] = tok[i]; i++; } root[i] = 0;
        } else if (!pat[0]) {                                                  // segundo argumento solto = padrao
            int i = 0; while (tok[i] && i < 63) { pat[i] = tok[i]; i++; } pat[i] = 0;
        }
    }
    vfs_ent_t probe;
    if (root[0] && vfs_stat(root, &probe) == 0 && !probe.is_dir) { say("find: isso nao e uma pasta\n"); return; }
    find_t f = { pat[0] ? pat : 0, type, 0 };
    int rc = fs_walk(root, find_cb, &f);
    if (rc < 0) { say("find: "); say(vfs_strerror(rc)); terminal_putchar('\n'); return; }
    if (!f.count) say("Nada encontrado.\n");
}

// ---- du --------------------------------------------------------------------------------------
typedef struct { uint32_t bytes, files, dirs; } du_t;
static int du_cb(const char *path, const vfs_ent_t *e, void *ud) {
    du_t *d = (du_t *)ud;
    (void)path;
    if (e->is_dir) d->dirs++; else { d->files++; d->bytes += e->size; }
    return 0;
}
static void say_size(uint32_t b) {
    if (b >= 1024 * 1024) { say_num(b >> 20); say("."); say_num(((b & 0xFFFFF) * 10) >> 20); say(" MB"); }
    else if (b >= 1024)   { say_num(b >> 10); say("."); say_num(((b & 1023) * 10) >> 10); say(" KB"); }
    else { say_num(b); say(" bytes"); }
}

static void do_du(const char *arg) {
    char root[128]; root[0] = 0;
    next_word(arg, root, sizeof root);
    vfs_ent_t probe;
    if (root[0] && vfs_stat(root, &probe) == 0 && !probe.is_dir) {
        say_num(probe.size); say("\t"); say(root); terminal_putchar('\n');
        return;
    }
    du_t d = { 0, 0, 0 };
    int rc = fs_walk(root, du_cb, &d);
    if (rc < 0) { say("du: "); say(vfs_strerror(rc)); terminal_putchar('\n'); return; }
    say_num(d.files); say(d.files == 1 ? " arquivo, " : " arquivos, ");
    say_num(d.dirs);  say(d.dirs == 1 ? " pasta, " : " pastas, ");
    say_size(d.bytes); terminal_putchar('\n');
}

// ---- somas de verificacao ----------------------------------------------------------------------
static const char hexd[] = "0123456789abcdef";
static void put_hex(const uint8_t *b, int n) {
    for (int i = 0; i < n; i++) { terminal_putchar(hexd[b[i] >> 4]); terminal_putchar(hexd[b[i] & 15]); }
}

// MD5 (RFC 1321)
static const uint32_t md5_k[64] = {
    0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
    0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
    0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
    0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
    0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
    0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
    0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
    0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391 };
static const uint8_t md5_s[64] = {
    7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22, 5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
    4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23, 6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21 };

typedef struct { uint32_t h[4]; uint8_t buf[64]; uint32_t len, fill; } md5_t;
#define ROL(x, c) (((x) << (c)) | ((x) >> (32 - (c))))

static void md5_block(md5_t *m, const uint8_t *p) {
    uint32_t w[16], a = m->h[0], b = m->h[1], c = m->h[2], d = m->h[3];
    for (int i = 0; i < 16; i++) w[i] = p[i*4] | (p[i*4+1] << 8) | (p[i*4+2] << 16) | ((uint32_t)p[i*4+3] << 24);
    for (int i = 0; i < 64; i++) {
        uint32_t f; int g;
        if (i < 16)      { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d;          g = (3 * i + 5) & 15; }
        else             { f = c ^ (b | ~d);       g = (7 * i) & 15; }
        uint32_t t = d; d = c; c = b;
        b = b + ROL(a + f + md5_k[i] + w[g], md5_s[i]);
        a = t;
    }
    m->h[0] += a; m->h[1] += b; m->h[2] += c; m->h[3] += d;
}
static void md5_init(md5_t *m) { m->h[0]=0x67452301; m->h[1]=0xefcdab89; m->h[2]=0x98badcfe; m->h[3]=0x10325476; m->len = 0; m->fill = 0; }
static void md5_update(md5_t *m, const uint8_t *p, uint32_t n) {
    m->len += n;
    while (n) {
        uint32_t k = 64 - m->fill; if (k > n) k = n;
        for (uint32_t i = 0; i < k; i++) m->buf[m->fill + i] = p[i];
        m->fill += k; p += k; n -= k;
        if (m->fill == 64) { md5_block(m, m->buf); m->fill = 0; }
    }
}
static void md5_final(md5_t *m, uint8_t out[16]) {
    uint32_t bits_lo = m->len << 3, bits_hi = m->len >> 29;
    uint8_t pad = 0x80;
    md5_update(m, &pad, 1);
    pad = 0;
    while (m->fill != 56) md5_update(m, &pad, 1);
    uint8_t l[8];
    for (int i = 0; i < 4; i++) { l[i] = (uint8_t)(bits_lo >> (8 * i)); l[4 + i] = (uint8_t)(bits_hi >> (8 * i)); }
    md5_update(m, l, 8);
    for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) out[i * 4 + k] = (uint8_t)(m->h[i] >> (8 * k));
}

enum { H_CRC, H_MD5, H_SHA256 };

static void hash_one(int kind, const uint8_t *d, uint32_t n) {
    if (kind == H_CRC) {
        uint32_t c = crc32_update(0, d, n);
        uint8_t b[4] = { (uint8_t)(c >> 24), (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c };
        put_hex(b, 4);
    } else if (kind == H_MD5) {
        md5_t m; uint8_t out[16];
        md5_init(&m); md5_update(&m, d, n); md5_final(&m, out);
        put_hex(out, 16);
    } else {
        Sha256 s; uint8_t out[32];
        sha256_init(&s); sha256_update(&s, d, n); sha256_final(&s, out);
        put_hex(out, 32);
    }
}

static void do_hash(int kind, const char *who, const char *arg) {
    char tok[128];
    int any = 0;
    while (*arg) {
        arg = next_word(arg, tok, sizeof tok);
        if (!tok[0]) break;
        any = 1;
        sh_in_t in;
        if (sh_in_open(who, tok, &in) < 0) continue;
        hash_one(kind, in.d, in.n);
        say("  "); say(tok); terminal_putchar('\n');
        sh_in_close(&in);
    }
    if (!any) {
        sh_in_t in;
        if (sh_in_open(who, "", &in) < 0) return;
        hash_one(kind, in.d, in.n);
        say("  -\n");
        sh_in_close(&in);
    }
}

int file_shell_command(const char *cmd) {
    const char *a;
    if ((a = word_after(cmd, "find")))      { do_find(a); return 1; }
    if ((a = word_after(cmd, "du")))        { do_du(a); return 1; }
    if ((a = word_after(cmd, "crc32")))     { do_hash(H_CRC, "crc32", a); return 1; }
    if ((a = word_after(cmd, "md5sum")))    { do_hash(H_MD5, "md5sum", a); return 1; }
    if ((a = word_after(cmd, "sha256sum"))) { do_hash(H_SHA256, "sha256sum", a); return 1; }
    return 0;
}
