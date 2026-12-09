// gzcmd.c - gzip / gunzip / zcat for the shell, working on any drive through the VFS.
#include <stdint.h>
#include "gzcmd.h"
#include "inflate.h"
#include "deflate.h"
#include "vfs.h"
#include "terminal.h"

static int ieq(char a, char b) {
    if (a >= 'A' && a <= 'Z') a += 32;
    if (b >= 'A' && b <= 'Z') b += 32;
    return a == b;
}

// devolve o texto depois de p quando o comando comeca com a palavra p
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

static void say(const char *s) { terminal_writestring(s); }

static void say_num(uint32_t v) {
    char b[12]; int i = 11;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    terminal_writestring(b + i);
}

static void fail(const char *who, const char *why) {
    say(who); say(": "); say(why); terminal_putchar('\n');
}

// Onde o nome do arquivo comeca no caminho (depois da ultima '/' ou ':')
static const char *base_of(const char *p) {
    const char *b = p;
    for (; *p; p++) if (*p == '/' || *p == ':') b = p + 1;
    return b;
}

static int same_path(const char *a, const char *b) {
    while (*a && *b) { if (!ieq(*a, *b)) return 0; a++; b++; }
    return *a == *b;
}

// Parece um nome 8.3 simples que qualquer unidade aceita? a plain 8.3 name that every drive accepts?
static int fits_8dot3(const char *n) {
    int nl = 0, el = 0, dot = 0;
    if (!*n) return 0;
    for (; *n; n++) {
        char c = *n;
        if (c == '.') { if (dot || !nl) return 0; dot = 1; continue; }
        if (c <= ' ' || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return 0;
        if (dot) { if (++el > 3) return 0; } else if (++nl > 8) return 0;
    }
    return !dot || el > 0;
}

typedef struct { int err; uint32_t bytes; } wctx_t;

static int file_sink(const uint8_t *buf, uint32_t len, void *ud) {
    wctx_t *w = (wctx_t *)ud;
    int rc = vfs_stream_append(buf, len);
    if (rc < 0) { w->err = rc; return 1; }
    w->bytes += len;
    return 0;
}

static int screen_sink(const uint8_t *buf, uint32_t len, void *ud) {
    (void)ud;
    for (uint32_t i = 0; i < len; i++) {
        uint8_t c = buf[i];
        if (c == '\n' || c == '\t') terminal_putchar((char)c);
        else if (c >= 32 && c < 127) terminal_putchar((char)c);
        else if (c != '\r') terminal_putchar('.');
    }
    return 0;
}

static void report_sizes(const char *a, uint32_t from, const char *b, uint32_t to, uint32_t ratio_num, uint32_t ratio_den) {
    say(a); say(" ("); say_num(from); say(" bytes) -> ");
    say(b); say(" ("); say_num(to); say(" bytes");
    if (ratio_den) { say(", "); say_num((uint32_t)((ratio_num * 100u) / ratio_den)); say("%"); }
    say(")\n");
}

static void do_gzip(const char *arg) {
    char tok[128], src[128], dst[128];
    int level = 6;
    src[0] = dst[0] = 0;
    while (*arg) {
        arg = next_word(arg, tok, sizeof tok);
        if (tok[0] == '-' && tok[1] >= '0' && tok[1] <= '9' && !tok[2]) level = tok[1] - '0';
        else if (!src[0]) { for (int i = 0; (src[i] = tok[i]); i++); }
        else if (!dst[0]) { for (int i = 0; (dst[i] = tok[i]); i++); }
    }
    if (!src[0]) { say("Uso: gzip [-0..-9] <arquivo> [saida.gz]\n"); return; }
    if (!dst[0] && vfs_change_ext(src, "gz", dst, sizeof dst) < 0) { fail("gzip", "caminho comprido demais"); return; }
    if (same_path(src, dst)) { fail("gzip", "a saida nao pode ser o proprio arquivo de entrada"); return; }

    const uint8_t *data; uint32_t size; void *rel;
    int rc = vfs_load(src, &data, &size, &rel);
    if (rc < 0) { fail("gzip", vfs_strerror(rc)); return; }
    rc = vfs_stream_begin(dst);
    if (rc < 0) { vfs_release(rel); fail("gzip", vfs_strerror(rc)); return; }

    wctx_t w = { 0, 0 };
    uint32_t outlen = 0;
    say("Comprimindo...\n");
    int r = gzip_compress(data, size, level, base_of(src), file_sink, &w, &outlen);
    if (r == 0) rc = vfs_stream_end(); else { vfs_stream_abort(); rc = 0; }
    vfs_release(rel);
    if (r == INF_ESINK) fail("gzip", vfs_strerror(w.err));
    else if (r) fail("gzip", inflate_strerror(r));
    else if (rc < 0) fail("gzip", vfs_strerror(rc));
    else report_sizes(src, size, dst, outlen, outlen, size);
}

static void do_gunzip(const char *arg) {
    char src[128], dst[128];
    arg = next_word(arg, src, sizeof src);
    next_word(arg, dst, sizeof dst);
    if (!src[0]) { say("Uso: gunzip <arquivo.gz> [saida]\n"); return; }

    const uint8_t *data; uint32_t size; void *rel;
    int rc = vfs_load(src, &data, &size, &rel);
    if (rc < 0) { fail("gunzip", vfs_strerror(rc)); return; }

    char name[40];
    uint32_t isize = 0;
    int r = gzip_peek(data, size, &isize, name, sizeof name);
    if (r) { vfs_release(rel); fail("gunzip", inflate_strerror(r)); return; }

    if (!dst[0]) {
        // Prefere o nome guardado dentro do .gz, na mesma pasta; senao troca a extensao
        const char *nb = base_of(name);
        if (fits_8dot3(nb)) {
            int k = 0; const char *b = base_of(src);
            for (const char *p = src; p < b && k < 100; p++) dst[k++] = *p;
            for (; *nb && k < 127; nb++) dst[k++] = *nb;
            dst[k] = 0;
        } else if (vfs_change_ext(src, "out", dst, sizeof dst) < 0) {
            vfs_release(rel); fail("gunzip", "caminho comprido demais"); return;
        }
    }
    if (same_path(src, dst)) { vfs_release(rel); fail("gunzip", "a saida nao pode ser o proprio arquivo de entrada"); return; }

    rc = vfs_stream_begin(dst);
    if (rc < 0) { vfs_release(rel); fail("gunzip", vfs_strerror(rc)); return; }
    wctx_t w = { 0, 0 };
    uint32_t outlen = 0;
    say("Descomprimindo...\n");
    r = gunzip_stream(data, size, file_sink, &w, &outlen);
    if (r == 0) rc = vfs_stream_end(); else { vfs_stream_abort(); rc = 0; }
    vfs_release(rel);
    if (r == INF_ESINK) fail("gunzip", vfs_strerror(w.err));
    else if (r) fail("gunzip", inflate_strerror(r));
    else if (rc < 0) fail("gunzip", vfs_strerror(rc));
    else report_sizes(src, size, dst, outlen, size, outlen);
}

static void do_zcat(const char *arg) {
    char src[128];
    next_word(arg, src, sizeof src);
    if (!src[0]) { say("Uso: zcat <arquivo.gz>\n"); return; }
    const uint8_t *data; uint32_t size; void *rel;
    int rc = vfs_load(src, &data, &size, &rel);
    if (rc < 0) { fail("zcat", vfs_strerror(rc)); return; }
    uint32_t outlen;
    int r = gunzip_stream(data, size, screen_sink, 0, &outlen);
    vfs_release(rel);
    terminal_putchar('\n');
    if (r) fail("zcat", inflate_strerror(r));
}

int gz_shell_command(const char *cmd) {
    const char *a;
    if ((a = word_after(cmd, "gzip")))   { do_gzip(a);   return 1; }
    if ((a = word_after(cmd, "gunzip"))) { do_gunzip(a); return 1; }
    if ((a = word_after(cmd, "zcat")))   { do_zcat(a);   return 1; }
    return 0;
}
