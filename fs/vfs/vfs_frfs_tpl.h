// vfs_frfs_tpl.h - molde da unidade FRFS (usado duas vezes: H: em RAM e C: em disco).
// Incluido por vfs_frfs.c com estas macros definidas:
//   PFX            prefixo das funcoes geradas (vr_ / vd_)
//   T_ENT          tipo da entrada da tabela      T_FREE / T_FILE / T_DIR   tipos
//   T_MAX          numero de entradas             T_NAME / T_EXT            tamanhos de nome e extensao
//   T_TABLE() T_CWD() T_SETCWD(i) T_CWDPATH(b,n) T_MKDIR(n) T_WRITE_IN(d,n,e,c,s)
//   T_DELETE(n,e,isdir) T_RENAME(n,e,nn,ne) T_SBEGIN(n,e) T_SAPPEND(d,l) T_SEND() T_SABORT()
//   T_FORMAT()  T_READ(idx, ptr_out)   e as funcoes INFO_FN / DRIVE_NAME / LETTER / DESC
#define CAT2(a, b) a##b
#define CAT(a, b)  CAT2(a, b)
#define F(n) CAT(PFX, n)

static int F(ieq)(const char *a, const char *b) {
    while (*a && *b) { if (up_(*a) != up_(*b)) return 0; a++; b++; }
    return *a == *b;
}

// Acha filho de 'parent' com esse nome (e extensao, se for arquivo) e do tipo pedido
static int F(find)(uint8_t parent, const char *name, const char *ext, uint8_t type) {
    T_ENT *t = T_TABLE();
    for (int i = 1; i < T_MAX; i++) {
        if (t[i].type != type || t[i].parent != parent) continue;
        if (!F(ieq)(t[i].name, name)) continue;
        if (type == T_FILE && !F(ieq)(t[i].ext, ext)) continue;
        return i;
    }
    return -1;
}

// "arq.txt" -> name "arq", ext "txt" (valida os tamanhos; nao corta em silencio)
static int F(split)(const char *leaf, char *name, char *ext) {
    int len = 0, dot = -1;
    while (leaf[len]) { if (leaf[len] == '.') dot = len; len++; }
    int nlen = (dot > 0) ? dot : len;
    int elen = (dot > 0) ? len - dot - 1 : 0;
    if (nlen < 1 || nlen > T_NAME || elen > T_EXT) return VFS_EINVAL;
    for (int i = 0; i < nlen; i++) name[i] = leaf[i];
    name[nlen] = 0;
    for (int i = 0; i < elen; i++) ext[i] = leaf[dot + 1 + i];
    ext[elen] = 0;
    return VFS_OK;
}

// Caminho -> pasta onde esta o ultimo componente. has_leaf = 0 se o caminho termina numa pasta.
static int F(resolve)(const char *path, uint8_t *dir, char *leaf, int *has_leaf) {
    T_ENT *t = T_TABLE();
    uint8_t cur = (is_sep_(*path)) ? 0 : T_CWD();
    const char *p = path, *end = path;
    while (*end) end++;
    while (end > p && is_sep_(end[-1])) end--;
    *has_leaf = 0;
    while (p < end && is_sep_(*p)) p++;
    while (p < end) {
        const char *s = p;
        while (p < end && !is_sep_(*p)) p++;
        int len = (int)(p - s);
        while (p < end && is_sep_(*p)) p++;
        int last = (p >= end);
        if (len > 12) return VFS_EINVAL;
        char comp[14];
        for (int i = 0; i < len; i++) comp[i] = s[i];
        comp[len] = 0;
        if (len == 1 && comp[0] == '.') continue;
        if (len == 2 && comp[0] == '.' && comp[1] == '.') { if (cur != 0) cur = t[cur].parent; continue; }
        if (last) { for (int i = 0; i <= len; i++) leaf[i] = comp[i]; *has_leaf = 1; break; }
        int idx = F(find)(cur, comp, "", T_DIR);
        if (idx < 0) return (F(find)(cur, comp, "", T_FILE) >= 0) ? VFS_ENOTDIR : VFS_ENOENT;
        cur = (uint8_t)idx;
    }
    *dir = cur;
    return VFS_OK;
}

// Executa com a pasta atual trocada (as funcoes do FRFS so trabalham na pasta atual)
static uint8_t F(push)(uint8_t dir) { uint8_t old = T_CWD(); T_SETCWD(dir); return old; }
static void    F(pop)(uint8_t old)  { T_SETCWD(T_TABLE()[old].type == T_DIR ? old : 0); }

static void F(fill)(const T_ENT *e, vfs_ent_t *o) {
    int n = 0;
    for (int j = 0; j < T_NAME && e->name[j] && e->name[j] != ' '; j++) o->name[n++] = e->name[j];
    if (e->type == T_FILE && e->ext[0]) {
        o->name[n++] = '.';
        for (int j = 0; j < T_EXT && e->ext[j] && e->ext[j] != ' '; j++) o->name[n++] = e->ext[j];
    }
    o->name[n] = 0;
    o->is_dir = (e->type == T_DIR);
    o->size = (e->type == T_FILE) ? e->size : 0;
    o->date = 0; o->time = 0;
}

static int F(list)(const char *path, int (*cb)(const vfs_ent_t *, void *), void *ud) {
    uint8_t dir; char leaf[14]; int has;
    int rc = F(resolve)(path, &dir, leaf, &has);
    if (rc) return rc;
    if (has) {
        int idx = F(find)(dir, leaf, "", T_DIR);
        if (idx < 0) {
            char n[10], e[4];
            return (F(split)(leaf, n, e) == 0 && F(find)(dir, n, e, T_FILE) >= 0) ? VFS_ENOTDIR : VFS_ENOENT;
        }
        dir = (uint8_t)idx;
    }
    T_ENT *t = T_TABLE();
    for (int pass = 0; pass < 2; pass++) {               // primeiro as pastas, depois os arquivos
        uint8_t want = pass ? T_FILE : T_DIR;
        for (int i = 1; i < T_MAX; i++) {
            if (t[i].type != want || t[i].parent != dir) continue;
            vfs_ent_t e; F(fill)(&t[i], &e);
            if (cb(&e, ud)) return VFS_OK;
        }
    }
    return VFS_OK;
}

static int F(stat)(const char *path, vfs_ent_t *o) {
    uint8_t dir; char leaf[14]; int has;
    int rc = F(resolve)(path, &dir, leaf, &has);
    if (rc) return rc;
    T_ENT *t = T_TABLE();
    if (!has) {
        if (dir == 0) { o->name[0] = '/'; o->name[1] = 0; o->is_dir = 1; o->size = 0; o->date = o->time = 0; }
        else F(fill)(&t[dir], o);
        return VFS_OK;
    }
    char name[10], ext[4];
    if (F(split)(leaf, name, ext) == 0) {
        int idx = F(find)(dir, name, ext, T_FILE);
        if (idx >= 0) { F(fill)(&t[idx], o); return VFS_OK; }
    }
    int idx = F(find)(dir, leaf, "", T_DIR);
    if (idx >= 0) { F(fill)(&t[idx], o); return VFS_OK; }
    return VFS_ENOENT;
}

static int F(read)(const char *path, const uint8_t **data, uint32_t *size, void **release) {
    uint8_t dir; char leaf[14]; int has;
    int rc = F(resolve)(path, &dir, leaf, &has);
    if (rc) return rc;
    if (!has) return VFS_EISDIR;
    char name[10], ext[4];
    int idx = -1;
    if (F(split)(leaf, name, ext) == 0) idx = F(find)(dir, name, ext, T_FILE);
    if (idx < 0) return (F(find)(dir, leaf, "", T_DIR) >= 0) ? VFS_EISDIR : VFS_ENOENT;
    T_ENT *t = T_TABLE();
    *release = 0;
    *size = t[idx].size;
    if (t[idx].size == 0) { *data = (const uint8_t *)""; return VFS_OK; }
    const char *ptr = 0;
    T_READ(idx, ptr);
    if (!ptr) return VFS_ENOMEM;
    *data = (const uint8_t *)ptr;
    return VFS_OK;
}

static int F(write)(const char *path, const uint8_t *data, uint32_t size) {
    uint8_t dir; char leaf[14]; int has;
    int rc = F(resolve)(path, &dir, leaf, &has);
    if (rc) return rc;
    if (!has) return VFS_EISDIR;
    char name[10], ext[4];
    rc = F(split)(leaf, name, ext);
    if (rc) return rc;
    if (!ext[0] && F(find)(dir, name, "", T_DIR) >= 0) return VFS_EISDIR;
    int r = T_WRITE_IN(dir, name, ext, (const char *)data, size);
    return r == 0 ? VFS_OK : (r == -2 ? VFS_EINVAL : VFS_ENOSPC);
}

static int F(del)(const char *path) {
    uint8_t dir; char leaf[14]; int has;
    int rc = F(resolve)(path, &dir, leaf, &has);
    if (rc) return rc;
    if (!has) return VFS_EISDIR;
    char name[10], ext[4];
    int idx = -1;
    if (F(split)(leaf, name, ext) == 0) idx = F(find)(dir, name, ext, T_FILE);
    if (idx < 0) return (F(find)(dir, leaf, "", T_DIR) >= 0) ? VFS_EISDIR : VFS_ENOENT;
    uint8_t old = F(push)(dir);
    int r = T_DELETE(name, ext, 0);
    F(pop)(old);
    return r == 0 ? VFS_OK : VFS_EIO;
}

static int F(mkdir)(const char *path) {
    uint8_t dir; char leaf[14]; int has;
    int rc = F(resolve)(path, &dir, leaf, &has);
    if (rc) return rc;
    if (!has) return VFS_EEXIST;
    uint8_t old = F(push)(dir);
    int r = T_MKDIR(leaf);
    F(pop)(old);
    if (r >= 0) return VFS_OK;
    return r == -3 ? VFS_EEXIST : (r == -2 ? VFS_EINVAL : VFS_ENOSPC);
}

static int F(rmdir)(const char *path) {
    uint8_t dir; char leaf[14]; int has;
    int rc = F(resolve)(path, &dir, leaf, &has);
    if (rc) return rc;
    if (!has) return VFS_EBUSY;                           // a raiz
    int idx = F(find)(dir, leaf, "", T_DIR);
    if (idx < 0) return (F(find)(dir, leaf, "", T_FILE) >= 0) ? VFS_ENOTDIR : VFS_ENOENT;
    T_ENT *t = T_TABLE();
    for (int i = 1; i < T_MAX; i++)
        if (t[i].type != T_FREE && t[i].parent == (uint8_t)idx) return VFS_ENOTEMPTY;
    for (uint8_t c = T_CWD(), g = 0; g < 64; g++) {       // nao apaga a pasta atual nem as que a contem
        if (c == (uint8_t)idx) return VFS_EBUSY;
        if (c == 0) break;
        c = t[c].parent;
    }
    uint8_t old = F(push)(dir);
    int r = T_DELETE(t[idx].name, "", 1);
    F(pop)(old);
    return r == 0 ? VFS_OK : VFS_EIO;
}

static int F(rename)(const char *from, const char *to) {
    uint8_t d1, d2; char l1[14], l2[14]; int h1, h2;
    int rc = F(resolve)(from, &d1, l1, &h1);
    if (rc) return rc;
    rc = F(resolve)(to, &d2, l2, &h2);
    if (rc) return rc;
    if (!h1) return VFS_EBUSY;
    if (!h2) return VFS_EINVAL;
    if (d1 != d2) return VFS_EINVAL;                     // so dentro da mesma pasta
    char on[10], oe[4], nn[10], ne[4];
    int src = -1;
    if (F(split)(l1, on, oe) == 0) src = F(find)(d1, on, oe, T_FILE);
    if (src < 0) return (F(find)(d1, l1, "", T_DIR) >= 0) ? VFS_EUNSUP : VFS_ENOENT;   // pastas nao se renomeiam
    rc = F(split)(l2, nn, ne);
    if (rc) return rc;
    if (F(find)(d1, nn, ne, T_FILE) >= 0) return VFS_EEXIST;
    if (!ne[0] && F(find)(d1, nn, "", T_DIR) >= 0) return VFS_EEXIST;
    uint8_t old = F(push)(d1);
    int r = T_RENAME(on, oe, nn, ne);
    F(pop)(old);
    return r == 0 ? VFS_OK : (r == -2 ? VFS_EEXIST : VFS_EINVAL);
}

static int F(cd)(const char *path) {
    uint8_t dir; char leaf[14]; int has;
    int rc = F(resolve)(path, &dir, leaf, &has);
    if (rc) return rc;
    if (has) {
        int idx = F(find)(dir, leaf, "", T_DIR);
        if (idx < 0) {
            char n[10], e[4];
            return (F(split)(leaf, n, e) == 0 && F(find)(dir, n, e, T_FILE) >= 0) ? VFS_ENOTDIR : VFS_ENOENT;
        }
        dir = (uint8_t)idx;
    }
    T_SETCWD(dir);
    return VFS_OK;
}

static void F(pwd)(char *buf, int n) {
    T_CWDPATH(buf, n);
    if (!buf[0]) { buf[0] = '/'; buf[1] = 0; }
}

static int F(format)(void) { T_FORMAT(); return VFS_OK; }

static int F(sbegin)(const char *path) {
    uint8_t dir; char leaf[14]; int has;
    int rc = F(resolve)(path, &dir, leaf, &has);
    if (rc) return rc;
    if (!has) return VFS_EISDIR;
    char name[10], ext[4];
    rc = F(split)(leaf, name, ext);
    if (rc) return rc;
    uint8_t old = F(push)(dir);
    int r = T_SBEGIN(name, ext);                          // o FRFS guarda a pasta no begin
    F(pop)(old);
    return r >= 0 ? VFS_OK : (r == -2 ? VFS_EINVAL : VFS_ENOSPC);
}
static int  F(sappend)(const uint8_t *d, uint32_t n) { return T_SAPPEND((const char *)d, n) >= 0 ? VFS_OK : VFS_ENOSPC; }
static int  F(send)(void)  { return T_SEND() >= 0 ? VFS_OK : VFS_ENOSPC; }
static void F(sabort)(void) { T_SABORT(); }

static int F(ready)(void) { return VFS_OK; }

const vfs_drive_t DRIVE_NAME = {
    LETTER, DESC, F(ready), F(list), F(stat), F(read), F(write), F(del), F(mkdir), F(rmdir),
    F(rename), F(cd), F(pwd), INFO_FN, F(format), F(sbegin), F(sappend), F(send), F(sabort)
};

#undef F
#undef CAT
#undef CAT2
