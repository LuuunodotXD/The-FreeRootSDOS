// fileops.c - copiar/mover/extrair para o explorador do Balloon (ver fileops.h).
#include "fileops.h"
#include "vfs.h"
#include "shell.h"
#include "kmalloc.h"
#include "inflate.h"
#include <stdint.h>

#define PMAX      96        // tamanho maximo de um caminho montado aqui
#define MAX_KIDS  256       // entradas lidas de uma pasta de uma vez
#define MAX_DEPTH 8         // profundidade maxima da copia de pastas

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static char upc(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }

// Copia s para d (com limite). Devolve o tamanho copiado.
static int scp(char *d, const char *s, int n) {
    int i = 0;
    while (s[i] && i < n - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
    return i;
}

const char *fo_basename(const char *path) {
    const char *b = path;
    for (const char *p = path; *p; p++) if (*p == '/' || *p == '\\' || *p == ':') b = p + 1;
    return b;
}

// dir + "/" + name -> out (nao duplica a barra: "C:/" + "x" = "C:/x")
static int join(char *out, int n, const char *dir, const char *name) {
    int i = scp(out, dir, n);
    if (i > 0 && out[i - 1] != '/' && out[i - 1] != ':' && i < n - 1) out[i++] = '/';
    else if (i > 0 && out[i - 1] == ':' && i < n - 1) out[i++] = '/';
    int k = 0;
    while (name[k] && i < n - 1) out[i++] = name[k++];
    out[i] = 0;
    return name[k] ? VFS_EINVAL : 0;
}

// "NOME.EXT" -> base (sem extensao) e ext; pastas passam is_dir = 1 e nao tem extensao
static void split_name(const char *nm, int is_dir, char *base, char *ext) {
    int dot = -1, len = slen(nm);
    for (int i = 0; i < len; i++) if (nm[i] == '.') dot = i;
    int bl = (is_dir || dot < 0) ? len : dot;
    if (bl > 8) bl = 8;
    for (int i = 0; i < bl; i++) base[i] = nm[i];
    base[bl] = 0;
    ext[0] = 0;
    if (!is_dir && dot >= 0) { int k = 0; for (int p = dot + 1; nm[p] && k < 3; p++) ext[k++] = nm[p]; ext[k] = 0; }
}

// Acha um nome livre em dir para (nome, is_dir). Tenta o proprio nome e depois ~1..~99.
static int free_name(const char *dir, const char *nm, int is_dir, char *outname, char *outpath, int outn) {
    char base[10], ext[4];
    split_name(nm, is_dir, base, ext);
    vfs_ent_t st;
    for (int n = 0; n <= 99; n++) {
        char cand[16];
        int bl = slen(base);
        int ci = 0;
        if (n == 0) {
            for (int i = 0; i < bl; i++) cand[ci++] = base[i];
        } else {
            char sfx[4]; int sl = 0;
            sfx[sl++] = '~';
            if (n >= 10) sfx[sl++] = (char)('0' + n / 10);
            sfx[sl++] = (char)('0' + n % 10);
            int keep = 8 - sl; if (bl < keep) keep = bl;
            for (int i = 0; i < keep; i++) cand[ci++] = base[i];
            for (int i = 0; i < sl; i++) cand[ci++] = sfx[i];
        }
        if (ext[0]) { cand[ci++] = '.'; for (int i = 0; ext[i]; i++) cand[ci++] = ext[i]; }
        cand[ci] = 0;
        char full[PMAX];
        if (join(full, sizeof full, dir, cand)) return VFS_EINVAL;
        if (vfs_stat(full, &st) != 0) {                 // nao existe: serve
            if (outname) scp(outname, cand, 16);
            scp(outpath, full, outn);
            return 0;
        }
    }
    return VFS_EEXIST;
}

// ---- Caminhos: a pasta 'inner' esta dentro de 'outer' (ou e ela mesma)? ----
static int is_inside(const char *outer, const char *inner) {
    char lo, li, co[PMAX], ci[PMAX];
    if (vfs_canon(outer, &lo, co, sizeof co) || vfs_canon(inner, &li, ci, sizeof ci)) return 0;
    if (lo != li) return 0;
    int n = slen(co);
    for (int i = 0; i < n; i++) if (upc(co[i]) != upc(ci[i])) return 0;
    return ci[n] == 0 || ci[n] == '/' || co[n - 1] == '/';
}

// Mesma pasta (a pasta do arquivo 'a' e a mesma de 'dir')?
static int same_parent(const char *a, const char *dir) {
    char la, ld, ca[PMAX], cd[PMAX];
    if (vfs_canon(a, &la, ca, sizeof ca) || vfs_canon(dir, &ld, cd, sizeof cd)) return 0;
    if (la != ld) return 0;
    int cut = 0;
    for (int i = 0; ca[i]; i++) if (ca[i] == '/') cut = i;      // posicao da ultima barra
    int dl = slen(cd);
    if (dl > 1 && cd[dl - 1] == '/') cd[--dl] = 0;
    if (cut == 0) return dl == 1 && cd[0] == '/';              // item na raiz
    if (dl != cut) return 0;
    for (int i = 0; i < cut; i++) if (upc(ca[i]) != upc(cd[i])) return 0;
    return 1;
}

// ---- Copia recursiva de pasta ----
typedef struct { vfs_ent_t *v; int n, full; } kids_t;
static int kids_cb(const vfs_ent_t *e, void *ud) {
    kids_t *k = (kids_t *)ud;
    if (e->name[0] == '.' ) return 0;                          // "." e ".."
    if (k->n >= MAX_KIDS) { k->full = 1; return 1; }
    k->v[k->n++] = *e;
    return 0;
}

static int copy_dir(const char *src, const char *dst, int depth) {
    if (depth > MAX_DEPTH) return VFS_EINVAL;
    int rc = vfs_mkdir(dst);
    if (rc && rc != VFS_EEXIST) return rc;
    kids_t k; k.n = 0; k.full = 0;
    k.v = (vfs_ent_t *)kmalloc(sizeof(vfs_ent_t) * MAX_KIDS);
    if (!k.v) return VFS_ENOMEM;
    rc = vfs_listdir(src, kids_cb, &k);
    if (rc >= 0 && !k.full) {
        rc = 0;
        for (int i = 0; i < k.n && rc == 0; i++) {
            char s2[PMAX], d2[PMAX];
            if (join(s2, sizeof s2, src, k.v[i].name) || join(d2, sizeof d2, dst, k.v[i].name)) { rc = VFS_EINVAL; break; }
            rc = k.v[i].is_dir ? copy_dir(s2, d2, depth + 1) : vfs_copy(s2, d2);
        }
    } else if (k.full) rc = VFS_ENOSPC;
    kfree(k.v);
    return rc;
}

int fo_transfer(const char *src, const char *dst_dir, int move, char *outpath, int outn) {
    vfs_ent_t se;
    int rc = vfs_stat(src, &se);
    if (rc) return rc;
    vfs_ent_t de;
    rc = vfs_stat(dst_dir, &de);
    if (rc) return rc;
    if (!de.is_dir && !(dst_dir[slen(dst_dir) - 1] == '/' || dst_dir[slen(dst_dir) - 1] == ':')) return VFS_ENOTDIR;

    if (se.is_dir && is_inside(src, dst_dir)) return VFS_EINVAL;          // pasta dentro dela mesma
    if (move && same_parent(src, dst_dir)) return VFS_ESAME;              // mover pra onde ja esta

    char nm[16], dst[PMAX];
    const char *bn = fo_basename(src);
    rc = free_name(dst_dir, bn, se.is_dir, nm, dst, sizeof dst);
    if (rc) return rc;

    if (se.is_dir) {
        rc = copy_dir(src, dst, 0);
        if (rc) { vfs_remove_tree(dst); return rc; }                      // nao deixa copia pela metade
        if (move) { rc = vfs_remove_tree(src); if (rc) return rc; }
    } else {
        rc = move ? vfs_move(src, dst) : vfs_copy(src, dst);
        if (rc) return rc;
    }
    if (outpath) scp(outpath, dst, outn);
    return 0;
}

int fo_make_unique_dir(const char *parent, const char *base, char *outpath, int outn) {
    char path[PMAX];
    int rc = free_name(parent, base, 1, 0, path, sizeof path);
    if (rc) return rc;
    rc = vfs_mkdir(path);
    if (rc) return rc;
    scp(outpath, path, outn);
    return 0;
}

// ---- Arquivos compactados ----
static int ext_eq(const char *e, const char *w) {
    for (int i = 0; ; i++) {
        char a = upc(e[i]);
        if (a != w[i]) return 0;
        if (!a) return 1;
    }
}

int fo_archive_kind(const char *ext) {
    if (ext_eq(ext, "ZIP")) return 1;
    if (ext_eq(ext, "TAR") || ext_eq(ext, "TGZ")) return 2;
    if (ext_eq(ext, "GZ")) return 3;
    return 0;
}

static const char *ext_of(const char *path) {
    const char *dot = 0;
    for (const char *p = fo_basename(path); *p; p++) if (*p == '.') dot = p + 1;
    return dot ? dot : "";
}

static int starts(const char *s, const char *pre) {
    while (*pre) { if (*s++ != *pre++) return 0; }
    return 1;
}
static int has(const char *s, int len, const char *needle) {
    int nl = slen(needle);
    for (int i = 0; i + nl <= len; i++) if (starts(s + i, needle)) return 1;
    return 0;
}

#define CAP_SZ 4096
// "NOME.EXT" cabe em 8.3? (uma letra no minimo, base ate 8, extensao ate 3, no maximo um ponto)
static int fits83(const char *n) {
    int dot = -1, len = slen(n);
    if (!len) return 0;
    for (int i = 0; i < len; i++) {
        if (n[i] == '.') { if (dot >= 0 || i == 0) return 0; dot = i; }
        else if (n[i] == '/' || n[i] == '\\' || n[i] == ' ' || n[i] == ':') return 0;
    }
    if (dot < 0) return len <= 8;
    return dot <= 8 && len - dot - 1 <= 3 && len - dot - 1 >= 0;
}

int fo_extract(const char *archive, const char *dest, char *msg, int msgn) {
    int kind = fo_archive_kind(ext_of(archive));
    if (!kind) { scp(msg, "nao e um arquivo compactado", msgn); return -1; }
    char cmd[PMAX * 3 + 16];
    int i = scp(cmd, kind == 1 ? "unzip " : kind == 2 ? "tar x " : "gunzip ", sizeof cmd);
    i += scp(cmd + i, archive, (int)sizeof cmd - i);
    if (kind == 3) {
        // O .gz guarda o nome do arquivo original; usa ele (dentro de dest) pra nao sobrescrever nada.
        const uint8_t *d; uint32_t sz, isz; void *rel; char nm[40];
        int rc = vfs_load(archive, &d, &sz, &rel);
        if (rc < 0) { scp(msg, vfs_strerror(rc), msgn); return -1; }
        int r = gzip_peek(d, sz, &isz, nm, sizeof nm);
        vfs_release(rel);
        if (r) { scp(msg, inflate_strerror(r), msgn); return -1; }
        const char *inner = fo_basename(nm);
        if (!fits83(inner)) inner = "ARQUIVO.OUT";
        if (dest && dest[0]) {
            char out[PMAX];
            if (join(out, sizeof out, dest, inner)) { scp(msg, "caminho comprido demais", msgn); return -1; }
            cmd[i++] = ' ';
            scp(cmd + i, out, (int)sizeof cmd - i);
        }
    } else if (dest && dest[0]) {
        cmd[i++] = ' ';
        scp(cmd + i, dest, (int)sizeof cmd - i);
    }
    char *out = (char *)kmalloc(CAP_SZ);
    if (!out) { scp(msg, "sem memoria", msgn); return -1; }
    shell_capture(cmd, out, CAP_SZ, 1);           // guarda o FINAL da saida (la fica o resumo)
    // Linha que comeca com "tar:", "unzip:", "gunzip:" ou "Uso:" e erro; "N com problema" tambem.
    int bad = 0;
    char last[96]; last[0] = 0;
    const char *p = out;
    while (*p) {
        const char *e = p;
        while (*e && *e != '\n') e++;
        int len = (int)(e - p);
        if (len > 0 && !(len == 1 && *p == '\r')) {
            if (starts(p, "tar:") || starts(p, "unzip:") || starts(p, "gunzip:") || starts(p, "Uso:")) bad = 1;
            if (has(p, len, "com problema")) bad = 1;
            int k = len < (int)sizeof last - 1 ? len : (int)sizeof last - 1;
            for (int j = 0; j < k; j++) last[j] = p[j];
            last[k] = 0;
        }
        p = *e ? e + 1 : e;
    }
    if (bad && !last[0]) scp(last, "falhou ao extrair", sizeof last);
    if (!last[0]) scp(last, "Extraido", sizeof last);
    scp(msg, last, msgn);
    kfree(out);
    return bad ? -1 : 0;
}

int fo_list_archive(const char *archive, char *out, int outn) {
    int kind = fo_archive_kind(ext_of(archive));
    if (kind != 1 && kind != 2) return -1;
    char cmd[PMAX + 16];
    int i = scp(cmd, kind == 1 ? "unzip -l " : "tar t ", sizeof cmd);
    scp(cmd + i, archive, (int)sizeof cmd - i);
    shell_capture(cmd, out, outn, 0);
    return 0;
}
