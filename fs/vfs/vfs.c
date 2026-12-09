// vfs.c - sistema de unidades: letras, caminhos "X:/pasta/arq", copia entre unidades.
// Os sistemas de arquivos de verdade ficam em vfs_frfs.c (H: e C:) e vfs_fat.c (A:).
#include "vfs.h"
#include "kmalloc.h"
#include "floppy.h"
#include <stdint.h>

#define MAX_DRIVES 26
#define MAXP       96                       // tamanho maximo de um caminho montado aqui dentro

static const vfs_drive_t *drives[MAX_DRIVES];   // indexado por letra - 'A'
static char active = 'C';

// ---------------------------------------------------------------- utilidades
static char upc(char c)   { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }
static int  is_sep(char c) { return c == '/' || c == '\\'; }
static int  slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void scopy(char *d, const char *s, int max) {
    int i = 0; while (s[i] && i < max - 1) { d[i] = s[i]; i++; } d[i] = 0;
}
static int seqi(const char *a, const char *b) {
    while (*a && *b) { if (upc(*a) != upc(*b)) return 0; a++; b++; }
    return *a == *b;
}
static void mcopy(void *d, const void *s, uint32_t n) {
    uint8_t *a = (uint8_t *)d; const uint8_t *b = (const uint8_t *)s; while (n--) *a++ = *b++;
}

const char *vfs_strerror(int c) {
    switch (c) {
    case VFS_OK:        return "ok";
    case VFS_EIO:       return "erro de leitura/gravacao";
    case VFS_ENOENT:    return "nao encontrado";
    case VFS_EEXIST:    return "ja existe";
    case VFS_ENOSPC:    return "sem espaco";
    case VFS_EINVAL:    return "nome invalido";
    case VFS_ENOTDIR:   return "nao e uma pasta";
    case VFS_EISDIR:    return "e uma pasta";
    case VFS_ENOTEMPTY: return "a pasta nao esta vazia";
    case VFS_EFORMAT:   return "formato desconhecido ou danificado";
    case VFS_ENOMEM:    return "sem memoria";
    case VFS_EROFS:     return "protegido contra gravacao";
    case VFS_ENODISK:   return "sem disquete (ou ilegivel)";
    case VFS_EBUSY:     return "essa pasta esta em uso";
    case VFS_EUNSUP:    return "essa unidade nao faz isso";
    case VFS_ENODRIVE:  return "unidade nao existe";
    case VFS_ESYSDISK:  return "o disquete e o disco do sistema (use C:)";
    case VFS_ESAME:     return "origem e destino sao o mesmo arquivo";
    }
    return "erro";
}

// ---------------------------------------------------------------- unidades
static void reg(const vfs_drive_t *d) { drives[d->letter - 'A'] = d; }

void vfs_init(void) {
    for (int i = 0; i < MAX_DRIVES; i++) drives[i] = 0;
    reg(&vfs_drive_floppy);
    if (floppy_unit_present(1)) reg(&vfs_drive_floppy_b);
    reg(&vfs_drive_disk);
    reg(&vfs_drive_ram);
    active = 'C';
}

char vfs_active(void) { return active; }

int vfs_drive_exists(char l) {
    l = upc(l);
    return l >= 'A' && l <= 'Z' && drives[l - 'A'] != 0;
}

int vfs_drive_count(void) {
    int n = 0;
    for (int i = 0; i < MAX_DRIVES; i++) if (drives[i]) n++;
    return n;
}

char vfs_drive_letter(int idx) {
    for (int i = 0; i < MAX_DRIVES; i++) if (drives[i] && idx-- == 0) return (char)('A' + i);
    return 0;
}

const char *vfs_drive_desc(char l) {
    return vfs_drive_exists(l) ? drives[upc(l) - 'A']->desc : "";
}

int vfs_set_active(char l) {
    l = upc(l);
    if (!vfs_drive_exists(l)) return VFS_ENODRIVE;
    int rc = drives[l - 'A']->ready();
    if (rc) return rc;
    active = l;
    return VFS_OK;
}

// "X:resto" -> unidade X e 'resto'; sem letra vale a unidade ativa
static int parse(const char *path, const vfs_drive_t **drv, const char **rest) {
    if (!path) path = "";
    while (*path == ' ') path++;
    char l = active;
    if (path[0] && path[1] == ':') {
        l = upc(path[0]);
        if (l < 'A' || l > 'Z') return VFS_EINVAL;
        path += 2;
    }
    if (!vfs_drive_exists(l)) return VFS_ENODRIVE;
    *drv = drives[l - 'A'];
    *rest = path;
    return VFS_OK;
}

// parse + deixa a unidade pronta (monta o disquete, etc.)
static int open_drive(const char *path, const vfs_drive_t **drv, const char **rest) {
    int rc = parse(path, drv, rest);
    if (rc) return rc;
    return (*drv)->ready();
}

// ---------------------------------------------------------------- caminho canonico
// Devolve "/a/b/c" (sempre absoluto, sem "." nem ".."), usando a pasta atual da unidade
// quando o caminho e relativo. Serve para comparar caminhos e montar destinos.
int vfs_canon(const char *path, char *letter, char *out, int outn) {
    const vfs_drive_t *d; const char *rest;
    int rc = parse(path, &d, &rest);
    if (rc) return rc;
    char comp[24][14]; int nc = 0;
    char cwd[MAXP]; cwd[0] = 0;

    const char *srcs[2]; int ns = 0;
    if (!is_sep(*rest)) {
        rc = d->ready();
        if (rc) return rc;
        d->pwd(cwd, sizeof cwd);
        srcs[ns++] = cwd;
    }
    srcs[ns++] = rest;
    for (int k = 0; k < ns; k++) {
        const char *p = srcs[k];
        while (*p) {
            while (is_sep(*p)) p++;
            const char *s = p;
            while (*p && !is_sep(*p)) p++;
            int len = (int)(p - s);
            if (len == 0) continue;
            if (len == 1 && s[0] == '.') continue;
            if (len == 2 && s[0] == '.' && s[1] == '.') { if (nc > 0) nc--; continue; }
            if (len > 12 || nc >= 24) return VFS_EINVAL;
            for (int i = 0; i < len; i++) comp[nc][i] = s[i];
            comp[nc][len] = 0; nc++;
        }
    }
    int pos = 0;
    if (nc == 0) { if (outn < 2) return VFS_EINVAL; out[pos++] = '/'; }
    for (int i = 0; i < nc; i++) {
        int l = slen(comp[i]);
        if (pos + 1 + l >= outn) return VFS_EINVAL;
        out[pos++] = '/';
        for (int j = 0; j < l; j++) out[pos++] = comp[i][j];
    }
    out[pos] = 0;
    if (letter) *letter = d->letter;
    return VFS_OK;
}

// ---------------------------------------------------------------- operacoes simples
int vfs_listdir(const char *path, int (*cb)(const vfs_ent_t *, void *), void *ud) {
    const vfs_drive_t *d; const char *r;
    int rc = open_drive(path, &d, &r);
    return rc ? rc : d->list(r, cb, ud);
}

int vfs_stat(const char *path, vfs_ent_t *e) {
    const vfs_drive_t *d; const char *r;
    int rc = open_drive(path, &d, &r);
    return rc ? rc : d->stat(r, e);
}

int vfs_load(const char *path, const uint8_t **data, uint32_t *size, void **release) {
    const vfs_drive_t *d; const char *r;
    int rc = open_drive(path, &d, &r);
    if (rc) return rc;
    *release = 0;
    return d->read(r, data, size, release);
}

void vfs_release(void *p) { if (p) kfree(p); }

int vfs_save(const char *path, const void *data, uint32_t size) {
    const vfs_drive_t *d; const char *r;
    int rc = open_drive(path, &d, &r);
    return rc ? rc : d->write(r, (const uint8_t *)data, size);
}

int vfs_remove(const char *path) {
    const vfs_drive_t *d; const char *r;
    int rc = open_drive(path, &d, &r);
    return rc ? rc : d->del(r);
}

int vfs_mkdir(const char *path) {
    const vfs_drive_t *d; const char *r;
    int rc = open_drive(path, &d, &r);
    return rc ? rc : d->mkdir(r);
}

int vfs_rmdir(const char *path) {
    const vfs_drive_t *d; const char *r;
    int rc = open_drive(path, &d, &r);
    return rc ? rc : d->rmdir(r);
}

int vfs_chdir(const char *path) {
    const vfs_drive_t *d; const char *r;
    int rc = open_drive(path, &d, &r);
    return rc ? rc : d->cd(r);
}

int vfs_getcwd(char drive, char *buf, int n) {
    char l = drive ? upc(drive) : active;
    if (!vfs_drive_exists(l)) { buf[0] = '/'; buf[1] = 0; return VFS_ENODRIVE; }
    const vfs_drive_t *d = drives[l - 'A'];
    int rc = d->ready();
    if (rc) { buf[0] = '/'; buf[1] = 0; return rc; }
    d->pwd(buf, n);
    return VFS_OK;
}

int vfs_info(char drive, vfs_info_t *out) {
    char l = drive ? upc(drive) : active;
    if (!vfs_drive_exists(l)) return VFS_ENODRIVE;
    const vfs_drive_t *d = drives[l - 'A'];
    int rc = d->ready();
    return rc ? rc : d->info(out);
}

int vfs_format(char drive) {
    char l = drive ? upc(drive) : active;
    if (!vfs_drive_exists(l)) return VFS_ENODRIVE;
    const vfs_drive_t *d = drives[l - 'A'];
    int rc = d->ready();
    if (rc) return rc;
    return d->format ? d->format() : VFS_EUNSUP;
}

// ---------------------------------------------------------------- renomear
// 'to' pode ser so o novo nome ("b.txt") ou um caminho na mesma pasta.
int vfs_rename(const char *from, const char *to) {
    const vfs_drive_t *d; const char *r;
    int rc = open_drive(from, &d, &r);
    if (rc) return rc;
    // Um nome sozinho ("b.txt") vale na pasta e na unidade de origem. Nao da pra interpretar
    // com parse(): ele resolveria na unidade ATIVA e "rename H:/a.txt b.txt" estando em C: falharia.
    int bare = to[0] != 0;
    for (const char *q = to; *q; q++) if (is_sep(*q) || *q == ':') { bare = 0; break; }
    if (bare) {
        char full[MAXP];
        int cut = 0;
        for (int i = 0; r[i]; i++) if (is_sep(r[i])) cut = i + 1;
        if (cut + slen(to) >= MAXP) return VFS_EINVAL;
        for (int i = 0; i < cut; i++) full[i] = r[i];
        scopy(full + cut, to, MAXP - cut);
        return d->rename(r, full);
    }
    const vfs_drive_t *d2; const char *r2;
    rc = parse(to, &d2, &r2);
    if (rc) return rc;
    if (d2 != d) return VFS_EUNSUP;                 // entre unidades: use move
    return d->rename(r, r2);
}

// ---------------------------------------------------------------- apagar tudo
static int rm_tree_in(const vfs_drive_t *d, char *path, int plen);

typedef struct { char names[40][14]; uint8_t dir[40]; int n; } RmList;

static int rm_collect(const vfs_ent_t *e, void *ud) {
    RmList *l = (RmList *)ud;
    if (l->n >= 40) return 1;
    scopy(l->names[l->n], e->name, 14);
    l->dir[l->n] = e->is_dir;
    l->n++;
    return 0;
}

static int rm_tree_in(const vfs_drive_t *d, char *path, int plen) {
    for (int guard = 0; guard < 64; guard++) {          // a lista e lida em lotes de 40
        RmList *l = (RmList *)kmalloc(sizeof(RmList));
        if (!l) return VFS_ENOMEM;
        l->n = 0;
        int rc = d->list(path, rm_collect, l);
        if (rc) { kfree(l); return rc; }
        if (l->n == 0) { kfree(l); break; }
        for (int i = 0; i < l->n; i++) {
            int nl = slen(l->names[i]);
            if (plen + 1 + nl >= MAXP) { kfree(l); return VFS_EINVAL; }
            path[plen] = '/';
            for (int j = 0; j <= nl; j++) path[plen + 1 + j] = l->names[i][j];
            rc = l->dir[i] ? rm_tree_in(d, path, plen + 1 + nl) : d->del(path);
            if (rc == 0 && l->dir[i]) rc = d->rmdir(path);
            path[plen] = 0;
            if (rc) { kfree(l); return rc; }
        }
        kfree(l);
    }
    return VFS_OK;
}

int vfs_remove_tree(const char *path) {
    char letter, canon[MAXP];
    int rc = vfs_canon(path, &letter, canon, sizeof canon);
    if (rc) return rc;
    const vfs_drive_t *d = drives[letter - 'A'];
    rc = d->ready();
    if (rc) return rc;
    vfs_ent_t e;
    rc = d->stat(canon, &e);
    if (rc) return rc;
    if (!e.is_dir) return d->del(canon);
    if (canon[1] == 0) return VFS_EBUSY;                // a raiz nao se apaga
    int len = slen(canon);
    rc = rm_tree_in(d, canon, len);
    if (rc) return rc;
    return d->rmdir(canon);
}

// ---------------------------------------------------------------- copiar e mover
static const char *base_of(const char *p) {
    const char *b = p;
    for (; *p; p++) if (is_sep(*p) || *p == ':') b = p + 1;
    return b;
}

// Descobre o caminho final do destino: se 'to' e uma pasta, usa o nome da origem dentro dela.
static int dest_path(const char *from, const char *to, char *out, int outn) {
    vfs_ent_t e;
    int is_dir = 0, ends_dir = 0;
    int tl = slen(to);
    if (tl > 0 && (is_sep(to[tl - 1]) || to[tl - 1] == ':')) ends_dir = 1;
    int rc = vfs_stat(to, &e);
    if (rc == 0) is_dir = e.is_dir;
    else if (rc != VFS_ENOENT && rc != VFS_ENOTDIR) return rc;
    if (!is_dir && !ends_dir && to[0] != 0) {            // novo nome de arquivo
        if (tl >= outn) return VFS_EINVAL;
        scopy(out, to, outn);
        return VFS_OK;
    }
    if (!is_dir && to[0] != 0 && rc != 0) return rc;     // "pasta/" que nao existe
    const char *name = base_of(from);
    int nl = slen(name);
    if (tl + 1 + nl >= outn) return VFS_EINVAL;
    scopy(out, to, outn);
    int pos = tl;
    if (pos > 0 && !is_sep(out[pos - 1]) && out[pos - 1] != ':') out[pos++] = '/';
    for (int i = 0; i <= nl; i++) out[pos + i] = name[i];
    return VFS_OK;
}

static int same_file(const char *a, const char *b) {
    char la, lb, ca[MAXP], cb[MAXP];
    if (vfs_canon(a, &la, ca, sizeof ca) || vfs_canon(b, &lb, cb, sizeof cb)) return 0;
    return la == lb && seqi(ca, cb);
}

int vfs_copy(const char *from, const char *to) {
    vfs_ent_t se;
    int rc = vfs_stat(from, &se);
    if (rc) return rc;
    if (se.is_dir) return VFS_EISDIR;
    char dst[MAXP];
    rc = dest_path(from, to, dst, sizeof dst);
    if (rc) return rc;
    if (same_file(from, dst)) return VFS_ESAME;

    const uint8_t *data; uint32_t size; void *rel;
    rc = vfs_load(from, &data, &size, &rel);
    if (rc) return rc;
    rc = vfs_save(dst, data, size);
    vfs_release(rel);
    return rc;
}

int vfs_move(const char *from, const char *to) {
    vfs_ent_t se;
    int rc = vfs_stat(from, &se);
    if (rc) return rc;
    char dst[MAXP];
    rc = dest_path(from, to, dst, sizeof dst);
    if (rc) return rc;
    if (same_file(from, dst)) return VFS_ESAME;

    // mesma unidade e mesma pasta: e so renomear
    char lf, lt, cf[MAXP], ct[MAXP];
    if (vfs_canon(from, &lf, cf, sizeof cf) == 0 && vfs_canon(dst, &lt, ct, sizeof ct) == 0 && lf == lt) {
        int a = slen(cf), b = slen(ct);
        while (a > 0 && cf[a - 1] != '/') a--;
        while (b > 0 && ct[b - 1] != '/') b--;
        int same_dir = (a == b);
        for (int i = 0; same_dir && i < a; i++) if (upc(cf[i]) != upc(ct[i])) same_dir = 0;
        if (same_dir) return vfs_rename(from, dst);
    }
    if (se.is_dir) return VFS_EUNSUP;                    // mover pasta entre lugares: ainda nao
    rc = vfs_copy(from, dst);
    if (rc) return rc;
    return vfs_remove(from);                             // so apaga a origem depois de gravar com sucesso
}

// ---------------------------------------------------------------- gravacao em partes
static const vfs_drive_t *stream_drv = 0;

int vfs_stream_begin(const char *path) {
    if (stream_drv) return VFS_EBUSY;
    const vfs_drive_t *d; const char *r;
    int rc = open_drive(path, &d, &r);
    if (rc) return rc;
    if (!d->sbegin) return VFS_EUNSUP;
    rc = d->sbegin(r);
    if (rc >= 0) stream_drv = d;
    return rc < 0 ? rc : 0;
}

int vfs_stream_append(const uint8_t *data, uint32_t len) {
    return stream_drv ? stream_drv->sappend(data, len) : VFS_EINVAL;
}

int vfs_stream_end(void) {
    if (!stream_drv) return VFS_EINVAL;
    const vfs_drive_t *d = stream_drv;
    stream_drv = 0;
    return d->send();
}

void vfs_stream_abort(void) {
    if (!stream_drv) return;
    const vfs_drive_t *d = stream_drv;
    stream_drv = 0;
    d->sabort();
}

// ---------------------------------------------------------------- compatibilidade
static void *compat_rel = 0;

static int mkname(const char *name, const char *ext, char *out, int n) {
    int i = 0;
    for (int j = 0; name && name[j] && i < n - 1; j++) out[i++] = name[j];
    if (ext && ext[0] && i < n - 1) {
        out[i++] = '.';
        for (int j = 0; ext[j] && i < n - 1; j++) out[i++] = ext[j];
    }
    out[i] = 0;
    return i;
}

const char *vfs_read(const char *name, const char *ext) {
    char path[24];
    mkname(name, ext, path, sizeof path);
    if (compat_rel) { vfs_release(compat_rel); compat_rel = 0; }
    const uint8_t *data; uint32_t size; void *rel = 0;
    if (vfs_load(path, &data, &size, &rel) != 0) return 0;
    if (size == 0) { vfs_release(rel); return 0; }
    compat_rel = rel;
    return (const char *)data;
}

int vfs_write(const char *name, const char *ext, const char *data, uint32_t size) {
    char path[24];
    mkname(name, ext, path, sizeof path);
    return vfs_save(path, data, size);
}

int vfs_delete(const char *name, const char *ext, int is_dir) {
    char path[24];
    mkname(name, ext, path, sizeof path);
    return is_dir ? vfs_remove_tree(path) : vfs_remove(path);
}

// ---------------------------------------------------------------- ajudas de nome
// Copia a primeira palavra de 'in'; se o ultimo pedaco do caminho nao tem extensao, poe '.ext'.
int vfs_default_ext(const char *in, const char *ext, char *out, int n) {
    int i = 0, dot = -1;
    while (*in == ' ') in++;
    while (in[i] && in[i] != ' ') {
        if (i >= n - 1) return VFS_EINVAL;
        out[i] = in[i];
        if (in[i] == '.') dot = i;
        if (in[i] == '/' || in[i] == ':') dot = -1;
        i++;
    }
    out[i] = 0;
    if (i == 0) return VFS_EINVAL;
    if (dot < 0 && ext && ext[0]) {
        int el = 0; while (ext[el]) el++;
        if (i + 1 + el >= n) return VFS_EINVAL;
        out[i++] = '.';
        for (int k = 0; ext[k]; k++) out[i++] = ext[k];
        out[i] = 0;
    }
    return VFS_OK;
}

// Troca (ou poe) a extensao do ultimo pedaco: "a/b.asm" + "bin" -> "a/b.bin"
int vfs_change_ext(const char *in, const char *ext, char *out, int n) {
    int i = 0, dot = -1;
    while (in[i]) {
        if (i >= n - 1) return VFS_EINVAL;
        out[i] = in[i];
        if (in[i] == '.') dot = i;
        if (in[i] == '/' || in[i] == ':') dot = -1;
        i++;
    }
    int end = dot >= 0 ? dot : i;
    int el = 0; while (ext[el]) el++;
    if (end + 1 + el >= n) return VFS_EINVAL;
    out[end++] = '.';
    for (int k = 0; k < el; k++) out[end++] = ext[k];
    out[end] = 0;
    return VFS_OK;
}
