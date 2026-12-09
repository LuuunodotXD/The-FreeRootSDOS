// vfs_fat.c - unidades A: e B: (disquetes FAT12). Liga o fat12.c ao driver de disquete.
// Cada drive tem o seu contexto no fat12 (FAT, pasta atual) e o seu estado no driver (floppy_select).
#include "vfs.h"
#include "fat12.h"
#include "floppy.h"
#include "kmalloc.h"
#include "io.h"
#include <stdint.h>

// ---------------------------------------------------------------------
//  Relogio (RTC/CMOS) para a data dos arquivos
// ---------------------------------------------------------------------
static uint8_t cmos(uint8_t reg) { outb(0x70, reg); return inb(0x71); }

static void rtc_fat_clock(uint16_t *date, uint16_t *time) {
    uint32_t guard = 0;
    while ((cmos(0x0A) & 0x80) && guard++ < 100000) { }          // espera a atualizacao do relogio acabar
    uint8_t s = cmos(0x00), mi = cmos(0x02), h = cmos(0x04), d = cmos(0x07), mo = cmos(0x08), y = cmos(0x09);
    uint8_t regb = cmos(0x0B);
    if (!(regb & 0x04)) {                                         // BCD -> binario
        s  = (uint8_t)((s  & 0x0F) + (s  >> 4) * 10);
        mi = (uint8_t)((mi & 0x0F) + (mi >> 4) * 10);
        h  = (uint8_t)(((h & 0x0F) + ((h & 0x70) >> 4) * 10) | (h & 0x80));
        d  = (uint8_t)((d  & 0x0F) + (d  >> 4) * 10);
        mo = (uint8_t)((mo & 0x0F) + (mo >> 4) * 10);
        y  = (uint8_t)((y  & 0x0F) + (y  >> 4) * 10);
    }
    if (!(regb & 0x02) && (h & 0x80)) h = (uint8_t)(((h & 0x7F) + 12) % 24);   // 12h -> 24h
    uint32_t year = 2000u + y;
    if (year < 1980 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59) {   // CMOS invalido
        *date = (1 << 5) | 1; *time = 0; return;
    }
    *date = (uint16_t)(((year - 1980) << 9) | ((uint32_t)mo << 5) | d);
    *time = (uint16_t)(((uint32_t)h << 11) | ((uint32_t)mi << 5) | (s / 2));
}

// ---------------------------------------------------------------------
//  Ligacao FAT12 <-> driver de disquete
// ---------------------------------------------------------------------
static int  dev_read(uint32_t lba, uint16_t n, uint8_t *b)        { return floppy_read_sel(lba, n, b); }
static int  dev_write(uint32_t lba, uint16_t n, const uint8_t *b) { return floppy_write_sel(lba, n, b); }
static int  dev_probe(void)                                       { return floppy_probe(); }
static int  dev_geometry(uint8_t spt, uint8_t heads, uint32_t total) { return floppy_set_geometry(spt, heads, total); }
static int  dev_changed(void)                                     { return floppy_media_changed(); }
static void dev_hold(int on)                                      { floppy_hold(on); }

static const Fat12Dev fdev = { dev_read, dev_write, dev_probe, dev_geometry, dev_changed, dev_hold };

static F12Ctx *ctx[2];
static int     attached[2];

// Poe o driver e o fat12 no drive 'u' (chamado no comeco de toda operacao)
static void sel(int u) {
    floppy_select(u);
    f12_ctx_switch(ctx[u]);
}

// Prepara o drive na primeira vez
static int fa_ready(int u) {
    floppy_select(u);
    if (attached[u]) { sel(u); return VFS_OK; }
    int rc = floppy_attach();
    if (rc == FLOPPY_ERR_SYSTEM) return VFS_ESYSDISK;
    if (rc != 0)                 return VFS_ENODRIVE;
    ctx[u] = f12_ctx_new();
    if (!ctx[u]) return VFS_ENOMEM;
    f12_ctx_switch(ctx[u]);
    f12_init(&fdev, rtc_fat_clock);
    attached[u] = 1;
    return VFS_OK;
}

static void fill(const F12Entry *e, vfs_ent_t *o) {
    int i = 0; while (e->name[i] && i < 12) { o->name[i] = e->name[i]; i++; }
    o->name[i] = 0;
    o->is_dir = (e->attr & F12_ATTR_DIR) != 0;
    o->size = e->size; o->date = e->date; o->time = e->time;
}

typedef struct { int (*cb)(const vfs_ent_t *, void *); void *ud; } ListCtx;

static int list_cb(const F12Entry *e, void *ud) {
    ListCtx *c = (ListCtx *)ud;
    if (e->name[0] == '.' && (e->name[1] == 0 || (e->name[1] == '.' && e->name[2] == 0))) return 0;   // "." e ".."
    vfs_ent_t v; fill(e, &v);
    return c->cb(&v, c->ud);
}

static int fa_list(int u, const char *path, int (*cb)(const vfs_ent_t *, void *), void *ud) {
    sel(u);
    ListCtx c = { cb, ud };
    return f12_list(path, list_cb, &c);
}

static int fa_stat(int u, const char *path, vfs_ent_t *o) {
    sel(u);
    F12Entry e;
    int rc = f12_stat(path, &e);
    if (rc) return rc;
    fill(&e, o);
    return VFS_OK;
}

static int fa_read(int u, const char *path, const uint8_t **data, uint32_t *size, void **release) {
    sel(u);
    uint8_t *d; uint32_t sz;
    int rc = f12_read_file(path, &d, &sz);
    if (rc) return rc;
    *data = d; *size = sz; *release = d;                      // quem chamou libera (tem '\0' depois)
    return VFS_OK;
}

static int fa_write(int u, const char *p, const uint8_t *d, uint32_t n) { sel(u); return f12_write_file(p, d, n); }
static int fa_del(int u, const char *p)    { sel(u); return f12_delete(p); }
static int fa_mkdir(int u, const char *p)  { sel(u); return f12_mkdir(p); }
static int fa_rmdir(int u, const char *p)  { sel(u); return f12_rmdir(p); }
static int fa_rename(int u, const char *a, const char *b) { sel(u); return f12_rename(a, b); }
static int fa_cd(int u, const char *p)     { sel(u); return f12_cd(p); }
static void fa_pwd(int u, char *b, int n)  { sel(u); f12_pwd(b, n); }

static int fa_info(int u, vfs_info_t *o) {
    sel(u);
    F12Info i;
    int rc = f12_info(&i);
    if (rc) return rc;
    int k = 0; while (i.label[k] && k < 11) { o->label[k] = i.label[k]; k++; }
    o->label[k] = 0;
    o->fstype[0] = 'F'; o->fstype[1] = 'A'; o->fstype[2] = 'T'; o->fstype[3] = '1'; o->fstype[4] = '2'; o->fstype[5] = 0;
    o->total_kb = i.total_kb;
    o->free_kb  = i.free_clusters * (i.cluster_bytes / 512) / 2;
    return VFS_OK;
}

// Formatacao rapida. Mantem a capacidade do disquete que esta no drive (lida do BPB);
// se o disquete nao tem um FAT valido, deduz pela taxa de dados detectada.
static int fa_format(int u) {
    sel(u);
    uint32_t kb = 0;
    F12Info i;
    int rc = f12_info(&i);
    if (rc == 0) kb = i.total_kb;
    else if (rc == F12_EFORMAT) {
        if (floppy_probe() != 0) return VFS_ENODISK;
        kb = (uint32_t)floppy_media_kb();
    } else return rc;
    rc = f12_format(kb, "");
    f12_unmount();                                  // o proximo acesso monta de novo
    sel(u);
    f12_unmount();
    return rc;
}

// ---------------------------------------------------------------------
//  Gravacao em partes: o FAT12 grava o arquivo inteiro de uma vez, entao o conteudo
//  vai juntando num buffer que cresce (dobrando) e e gravado no end().
// ---------------------------------------------------------------------
static struct { int active, failed; char path[96]; uint8_t *buf; uint32_t cap, len; } st[2];

static void st_free(int u) { if (st[u].buf) kfree(st[u].buf); st[u].buf = 0; st[u].active = 0; }

static int fa_sbegin(int u, const char *path) {
    if (st[u].active) return VFS_EBUSY;
    int i = 0; while (path[i] && i < 95) { st[u].path[i] = path[i]; i++; } st[u].path[i] = 0;
    if (path[i]) return VFS_EINVAL;
    vfs_ent_t e;                                              // ja falha aqui se a pasta nao existe / e uma pasta
    int rc = fa_stat(u, path, &e);
    if (rc == 0 && e.is_dir) return VFS_EISDIR;
    if (rc != 0 && rc != VFS_ENOENT) return rc;
    st[u].active = 1; st[u].failed = 0; st[u].buf = 0; st[u].cap = 0; st[u].len = 0;
    return VFS_OK;
}

static int fa_sappend(int u, const uint8_t *d, uint32_t n) {
    if (!st[u].active || st[u].failed) return VFS_EIO;
    if (st[u].len + n > st[u].cap) {
        uint32_t cap = st[u].cap ? st[u].cap : 4096;
        while (cap < st[u].len + n) cap *= 2;
        uint8_t *p = (uint8_t *)kmalloc(cap);
        if (!p) { st[u].failed = 1; return VFS_ENOMEM; }
        for (uint32_t i = 0; i < st[u].len; i++) p[i] = st[u].buf[i];
        if (st[u].buf) kfree(st[u].buf);
        st[u].buf = p; st[u].cap = cap;
    }
    for (uint32_t i = 0; i < n; i++) st[u].buf[st[u].len + i] = d[i];
    st[u].len += n;
    return VFS_OK;
}

static int fa_send(int u) {
    if (!st[u].active) return VFS_EINVAL;
    if (st[u].failed) { st_free(u); return VFS_ENOMEM; }
    sel(u);
    int rc = f12_write_file(st[u].path, st[u].buf, st[u].len);
    st_free(u);
    return rc;
}

static void fa_sabort(int u) { st_free(u); }

// ---------------------------------------------------------------------
//  Uma tabela de unidade por drive (as funcoes so repassam o numero do drive)
// ---------------------------------------------------------------------
#define FA_DRIVE(U, LETTER, DESC, NAME, SYM) \
    static int  NAME##_ready(void)  { return fa_ready(U); } \
    static int  NAME##_list(const char *p, int (*cb)(const vfs_ent_t *, void *), void *ud) { return fa_list(U, p, cb, ud); } \
    static int  NAME##_stat(const char *p, vfs_ent_t *e) { return fa_stat(U, p, e); } \
    static int  NAME##_read(const char *p, const uint8_t **d, uint32_t *n, void **r) { return fa_read(U, p, d, n, r); } \
    static int  NAME##_write(const char *p, const uint8_t *d, uint32_t n) { return fa_write(U, p, d, n); } \
    static int  NAME##_del(const char *p)   { return fa_del(U, p); } \
    static int  NAME##_mkdir(const char *p) { return fa_mkdir(U, p); } \
    static int  NAME##_rmdir(const char *p) { return fa_rmdir(U, p); } \
    static int  NAME##_rename(const char *a, const char *b) { return fa_rename(U, a, b); } \
    static int  NAME##_cd(const char *p)    { return fa_cd(U, p); } \
    static void NAME##_pwd(char *b, int n)  { fa_pwd(U, b, n); } \
    static int  NAME##_info(vfs_info_t *o)  { return fa_info(U, o); } \
    static int  NAME##_format(void)         { return fa_format(U); } \
    static int  NAME##_sbegin(const char *p) { return fa_sbegin(U, p); } \
    static int  NAME##_sappend(const uint8_t *d, uint32_t n) { return fa_sappend(U, d, n); } \
    static int  NAME##_send(void)           { return fa_send(U); } \
    static void NAME##_sabort(void)         { fa_sabort(U); } \
    const vfs_drive_t SYM = { \
        LETTER, DESC, NAME##_ready, NAME##_list, NAME##_stat, NAME##_read, NAME##_write, NAME##_del, \
        NAME##_mkdir, NAME##_rmdir, NAME##_rename, NAME##_cd, NAME##_pwd, NAME##_info, NAME##_format, \
        NAME##_sbegin, NAME##_sappend, NAME##_send, NAME##_sabort };

FA_DRIVE(0, 'A', "disquete (FAT12)",   drv_a, vfs_drive_floppy)
FA_DRIVE(1, 'B', "disquete 2 (FAT12)", drv_b, vfs_drive_floppy_b)
