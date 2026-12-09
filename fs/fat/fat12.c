// fat12.c - FAT12 (disquetes e imagens). Ver fat12.h.
//
// Estrategia: tudo e lido inteiro para a RAM (a FAT e cada diretorio sao pequenos) e as
// gravacoes sao imediatas ("write-through"), na ordem que deixa o disco consistente se o
// disquete for retirado no meio: dados -> FAT -> entrada do diretorio (criar)
// e entrada do diretorio -> FAT (apagar).
#include "fat12.h"
#include "kmalloc.h"
#include <stdint.h>

#define SEC 512

static const Fat12Dev *dev;
static void (*clock_fn)(uint16_t *date, uint16_t *time);

static int mounted;
typedef struct {
    uint16_t bps;
    uint8_t  spc;
    uint16_t rsvd;
    uint8_t  nfats;
    uint16_t root_ents;
    uint32_t total;
    uint16_t fat_secs;
    uint16_t spt, heads;
    uint8_t  media;
    uint32_t fat_lba, root_lba, root_secs, data_lba, nclust, cbytes;
    char     label[12];
} F12Geom;
static F12Geom I;

static uint8_t *fat;              // copia da FAT 1
static uint32_t fat_bytes;
static uint16_t cwd_cluster;      // 0 = raiz
static char     cwd_path[128];
static int      fat_dlo = -1, fat_dhi = -1;   // setores da FAT alterados desde a ultima gravacao

// ---------------------------------------------------------------- utilidades
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void mcopy(void *d, const void *s, uint32_t n) { uint8_t *a = d; const uint8_t *b = s; while (n--) *a++ = *b++; }
static void mzero(void *d, uint32_t n) { uint8_t *a = d; while (n--) *a++ = 0; }
static int  mcmp(const void *x, const void *y, uint32_t n) {
    const uint8_t *a = x, *b = y;
    for (uint32_t i = 0; i < n; i++) if (a[i] != b[i]) return 1;
    return 0;
}

// ---------------------------------------------------------------- varias unidades
// O estado acima e o da unidade "ativa". f12_ctx_switch() guarda esse estado no contexto
// que estava em uso e carrega o do novo: cada disquete tem a sua FAT, pasta atual, etc.
struct F12Ctx {
    const Fat12Dev *dev;
    int      mounted;
    F12Geom  I;
    uint8_t *fat;
    uint32_t fat_bytes;
    uint16_t cwd_cluster;
    char     cwd_path[128];
    int      fat_dlo, fat_dhi;
};

static F12Ctx *cur_ctx;

F12Ctx *f12_ctx_new(void) {
    F12Ctx *c = (F12Ctx *)kmalloc(sizeof(F12Ctx));
    if (!c) return 0;
    mzero(c, sizeof *c);
    c->fat_dlo = c->fat_dhi = -1;
    c->cwd_path[0] = '/';
    return c;
}

void f12_ctx_switch(F12Ctx *to) {
    if (to == cur_ctx) return;
    if (cur_ctx) {
        cur_ctx->dev = dev; cur_ctx->mounted = mounted; cur_ctx->I = I;
        cur_ctx->fat = fat; cur_ctx->fat_bytes = fat_bytes; cur_ctx->cwd_cluster = cwd_cluster;
        mcopy(cur_ctx->cwd_path, cwd_path, sizeof cwd_path);
        cur_ctx->fat_dlo = fat_dlo; cur_ctx->fat_dhi = fat_dhi;
    }
    if (to) {
        dev = to->dev; mounted = to->mounted; I = to->I;
        fat = to->fat; fat_bytes = to->fat_bytes; cwd_cluster = to->cwd_cluster;
        mcopy(cwd_path, to->cwd_path, sizeof cwd_path);
        fat_dlo = to->fat_dlo; fat_dhi = to->fat_dhi;
    }
    cur_ctx = to;
}

void f12_init(const Fat12Dev *d, void (*clock)(uint16_t *date, uint16_t *time)) {
    dev = d;
    clock_fn = clock;
    mounted = 0;
}

const char *f12_strerror(int c) {
    switch (c) {
    case F12_OK:        return "ok";
    case F12_EIO:       return "erro de leitura/gravacao no disquete";
    case F12_ENOENT:    return "nao encontrado";
    case F12_EEXIST:    return "ja existe";
    case F12_ENOSPC:    return "sem espaco no disquete";
    case F12_EINVAL:    return "nome invalido (use 8.3: letras, numeros, _ - ~)";
    case F12_ENOTDIR:   return "nao e um diretorio";
    case F12_EISDIR:    return "e um diretorio";
    case F12_ENOTEMPTY: return "diretorio nao esta vazio";
    case F12_EFORMAT:   return "o disquete nao e FAT12";
    case F12_ENOMEM:    return "sem memoria";
    case F12_EROFS:     return "disquete protegido contra gravacao";
    case F12_ENODISK:   return "sem disquete (ou nao legivel)";
    case F12_EBUSY:     return "diretorio em uso";
    }
    return "erro";
}

// ---------------------------------------------------------------- E/S de setores
static int rd(uint32_t lba, uint32_t count, uint8_t *buf) {
    while (count) {                                   // a camada de baixo recebe no maximo 65535 setores
        uint16_t n = count > 0x8000 ? 0x8000 : (uint16_t)count;
        if (dev->read(lba, n, buf) != 0) return F12_EIO;
        lba += n; count -= n; buf += (uint32_t)n * SEC;
    }
    return F12_OK;
}

static int wr(uint32_t lba, uint32_t count, const uint8_t *buf) {
    while (count) {
        uint16_t n = count > 0x8000 ? 0x8000 : (uint16_t)count;
        int rc = dev->write(lba, n, buf);
        if (rc == -3) return F12_EROFS;
        if (rc != 0)  return F12_EIO;
        lba += n; count -= n; buf += (uint32_t)n * SEC;
    }
    return F12_OK;
}

// ---------------------------------------------------------------- FAT12
static uint32_t fat_get(uint32_t c) {
    if (c >= I.nclust + 2) return 0xFFF;
    uint32_t o = c + c / 2;
    uint32_t v = (uint32_t)fat[o] | ((uint32_t)fat[o + 1] << 8);
    return (c & 1) ? (v >> 4) : (v & 0xFFF);
}

static void fat_set(uint32_t c, uint32_t val) {
    if (c >= I.nclust + 2) return;
    uint32_t o = c + c / 2;
    val &= 0xFFF;
    int s0 = (int)(o / SEC), s1 = (int)((o + 1) / SEC);
    if (fat_dlo < 0 || s0 < fat_dlo) fat_dlo = s0;
    if (s1 > fat_dhi) fat_dhi = s1;
    if (c & 1) {
        fat[o]     = (uint8_t)((fat[o] & 0x0F) | ((val & 0x0F) << 4));
        fat[o + 1] = (uint8_t)(val >> 4);
    } else {
        fat[o]     = (uint8_t)val;
        fat[o + 1] = (uint8_t)((fat[o + 1] & 0xF0) | (val >> 8));
    }
}

static int is_eoc(uint32_t v) { return v >= 0xFF8; }

static uint32_t cluster_lba(uint32_t c) { return I.data_lba + (c - 2) * I.spc; }

// Grava so os setores da FAT que mudaram (uma entrada de 12 bits mexe em 1 ou 2 setores),
// em todas as copias. Antes isto regravava a FAT inteira (ate 18 setores) a cada arquivo.
static int fat_flush(void) {
    if (fat_dlo < 0) return F12_OK;
    if (fat_dhi >= (int)I.fat_secs) fat_dhi = (int)I.fat_secs - 1;
    uint32_t n = (uint32_t)(fat_dhi - fat_dlo + 1);
    for (uint32_t k = 0; k < I.nfats; k++) {
        int rc = wr(I.fat_lba + k * I.fat_secs + (uint32_t)fat_dlo, n, fat + (uint32_t)fat_dlo * SEC);
        if (rc) return rc;
    }
    fat_dlo = fat_dhi = -1;
    return F12_OK;
}

static void free_chain(uint32_t c) {
    for (uint32_t guard = 0; c >= 2 && c < 0xFF7 && guard <= I.nclust; guard++) {
        uint32_t next = fat_get(c);
        fat_set(c, 0);
        c = next;
    }
}

static uint32_t free_count(void) {
    uint32_t n = 0;
    for (uint32_t c = 2; c < I.nclust + 2; c++) if (fat_get(c) == 0) n++;
    return n;
}

// Reserva n clusters encadeados (primeiro livre primeiro); a cadeia termina em EOC.
static int alloc_chain(uint32_t n, uint16_t *first) {
    uint32_t prev = 0, got = 0;
    *first = 0;
    for (uint32_t c = 2; c < I.nclust + 2 && got < n; c++) {
        if (fat_get(c) != 0) continue;
        if (prev) fat_set(prev, c); else *first = (uint16_t)c;
        fat_set(c, 0xFFF);
        prev = c;
        got++;
    }
    if (got < n) {
        if (*first) free_chain(*first);
        *first = 0;
        return F12_ENOSPC;
    }
    return F12_OK;
}

// ---------------------------------------------------------------- montagem
void f12_unmount(void) {
    if (fat) { kfree(fat); fat = 0; }
    mounted = 0;
    fat_dlo = fat_dhi = -1;
    cwd_cluster = 0;
    cwd_path[0] = '/'; cwd_path[1] = '\0';
}

int f12_mounted(void) { return mounted; }

static int mount_inner(void) {
    f12_unmount();
    if (!dev) return F12_ENODISK;
    if (dev->probe && dev->probe() != 0) return F12_ENODISK;

    uint8_t *bs = (uint8_t *)kmalloc(SEC);
    if (!bs) return F12_ENOMEM;
    if (rd(0, 1, bs) != 0) { kfree(bs); return F12_ENODISK; }

    I.bps       = rd16(bs + 11);
    I.spc       = bs[13];
    I.rsvd      = rd16(bs + 14);
    I.nfats     = bs[16];
    I.root_ents = rd16(bs + 17);
    uint32_t t16 = rd16(bs + 19);
    I.media     = bs[21];
    I.fat_secs  = rd16(bs + 22);
    I.spt       = rd16(bs + 24);
    I.heads     = rd16(bs + 26);
    I.total     = t16 ? t16 : rd32(bs + 32);

    int ok = I.bps == SEC && I.spc && (I.spc & (I.spc - 1)) == 0 && I.rsvd >= 1 &&
             I.nfats >= 1 && I.nfats <= 2 && I.root_ents > 0 && I.fat_secs > 0 &&
             I.media >= 0xF0 && I.total > 0;
    int nobpb = 0;
    if (!ok) {
        // Disquete do DOS 1.x/2.x: nao tem BPB, so o byte de "media" da FAT diz o formato
        if (rd(1, 1, bs) == 0 && bs[1] == 0xFF && bs[2] == 0xFF) {
            static const struct { uint8_t media, spc; uint16_t root, total, fat, spt; uint8_t heads; } old[] = {
                { 0xFC, 1,  64, 360, 2, 9, 1 },     // 180K
                { 0xFD, 2, 112, 720, 2, 9, 2 },     // 360K
                { 0xFE, 1,  64, 320, 1, 8, 1 },     // 160K
                { 0xFF, 2, 112, 640, 1, 8, 2 },     // 320K
            };
            for (unsigned k = 0; k < sizeof old / sizeof old[0]; k++) {
                if (old[k].media != bs[0]) continue;
                I.bps = SEC; I.spc = old[k].spc; I.rsvd = 1; I.nfats = 2; I.root_ents = old[k].root;
                I.total = old[k].total; I.media = old[k].media; I.fat_secs = old[k].fat;
                I.spt = old[k].spt; I.heads = old[k].heads;
                nobpb = 1; ok = 1;
                break;
            }
        }
    }
    if (!ok) { kfree(bs); return F12_EFORMAT; }

    I.root_secs = ((uint32_t)I.root_ents * 32 + SEC - 1) / SEC;
    I.fat_lba   = I.rsvd;
    I.root_lba  = I.fat_lba + (uint32_t)I.nfats * I.fat_secs;
    I.data_lba  = I.root_lba + I.root_secs;
    if (I.data_lba >= I.total) { kfree(bs); return F12_EFORMAT; }
    I.nclust    = (I.total - I.data_lba) / I.spc;
    I.cbytes    = (uint32_t)I.spc * SEC;
    if (I.nclust == 0 || I.nclust >= 4085) { kfree(bs); return F12_EFORMAT; }                // FAT16/32
    if ((uint32_t)I.fat_secs * SEC < ((I.nclust + 2) * 3 + 1) / 2) { kfree(bs); return F12_EFORMAT; }

    // rotulo do BPB (substituido pelo da raiz, se houver)
    for (int i = 0; i < 11; i++) I.label[i] = (!nobpb && bs[38] == 0x29) ? (char)bs[43 + i] : ' ';
    I.label[11] = 0;
    kfree(bs);

    if (dev->geometry && I.spt && I.heads) dev->geometry((uint8_t)I.spt, (uint8_t)I.heads, I.total);

    fat_bytes = (uint32_t)I.fat_secs * SEC;
    fat = (uint8_t *)kmalloc(fat_bytes + 2);
    if (!fat) return F12_ENOMEM;
    if (rd(I.fat_lba, I.fat_secs, fat) != 0) { kfree(fat); fat = 0; return F12_EIO; }

    // rotulo de volume na raiz
    uint8_t *root = (uint8_t *)kmalloc(I.root_secs * SEC);
    if (root && rd(I.root_lba, I.root_secs, root) == 0) {
        for (uint32_t i = 0; i < I.root_ents; i++) {
            uint8_t *e = root + i * 32;
            if (e[0] == 0x00) break;
            if (e[0] != 0xE5 && (e[11] & 0x0F) != 0x0F && (e[11] & F12_ATTR_VOLUME)) {
                for (int k = 0; k < 11; k++) I.label[k] = (char)e[k];
                break;
            }
        }
    }
    if (root) kfree(root);
    for (int i = 10; i >= 0 && I.label[i] == ' '; i--) I.label[i] = 0;

    mounted = 1;
    cwd_cluster = 0;
    cwd_path[0] = '/'; cwd_path[1] = '\0';
    return F12_OK;
}

int f12_mount(void) {
    if (dev && dev->hold) dev->hold(1);
    int rc = mount_inner();
    if (dev && dev->hold) dev->hold(0);
    return rc;
}

// Antes de cada operacao: segura o motor, detecta troca de disquete e monta se preciso
static int begin(void) {
    if (!dev) return F12_ENODISK;
    if (dev->hold) dev->hold(1);
    if (mounted && dev->changed && dev->changed()) f12_unmount();
    if (!mounted) {
        int rc = mount_inner();
        if (rc) { if (dev->hold) dev->hold(0); return rc; }
    }
    return F12_OK;
}

static int finish(int rc) {
    if (dev && dev->hold) dev->hold(0);
    return rc;
}

int f12_info(F12Info *o) {
    int rc = begin();
    if (rc) return rc;
    for (int i = 0; i < 12; i++) o->label[i] = I.label[i];
    o->total_kb = I.total / 2;
    o->spt = I.spt; o->heads = I.heads;
    o->cluster_bytes = I.cbytes;
    o->total_clusters = I.nclust;
    o->free_clusters = free_count();
    return finish(F12_OK);
}

// ---------------------------------------------------------------- diretorios
typedef struct {
    uint16_t  cluster;        // 0 = raiz
    uint8_t  *buf;
    uint32_t  len;            // bytes
    uint16_t *chain;          // clusters (subdiretorio)
    uint32_t  nclu;
    int       dirty_lo, dirty_hi;
} Dir;

static void dir_free(Dir *d) {
    if (d->buf)   kfree(d->buf);
    if (d->chain) kfree(d->chain);
    d->buf = 0; d->chain = 0;
}

static int dir_load(uint16_t cluster, Dir *d) {
    d->cluster = cluster; d->buf = 0; d->chain = 0; d->len = 0; d->nclu = 0;
    d->dirty_lo = -1; d->dirty_hi = -1;

    if (cluster == 0) {
        d->len = I.root_secs * SEC;
        d->buf = (uint8_t *)kmalloc(d->len);
        if (!d->buf) return F12_ENOMEM;
        if (rd(I.root_lba, I.root_secs, d->buf) != 0) { dir_free(d); return F12_EIO; }
        return F12_OK;
    }

    uint32_t n = 0, c = cluster;
    while (c >= 2 && c < 0xFF7 && n <= I.nclust) { n++; c = fat_get(c); }
    if (n == 0 || n > I.nclust) return F12_EFORMAT;
    d->nclu  = n;
    d->chain = (uint16_t *)kmalloc(n * 2);
    d->len   = n * I.cbytes;
    d->buf   = (uint8_t *)kmalloc(d->len);
    if (!d->chain || !d->buf) { dir_free(d); return F12_ENOMEM; }

    c = cluster;
    for (uint32_t i = 0; i < n; i++) { d->chain[i] = (uint16_t)c; c = fat_get(c); }
    for (uint32_t i = 0; i < n; ) {                                  // le por trechos contiguos
        uint32_t j = i + 1;
        while (j < n && d->chain[j] == d->chain[j - 1] + 1) j++;
        if (rd(cluster_lba(d->chain[i]), (j - i) * I.spc, d->buf + i * I.cbytes) != 0) { dir_free(d); return F12_EIO; }
        i = j;
    }
    return F12_OK;
}

static uint32_t dir_sec_lba(const Dir *d, uint32_t sidx) {
    if (d->cluster == 0) return I.root_lba + sidx;
    return cluster_lba(d->chain[sidx / I.spc]) + sidx % I.spc;
}

static void dir_mark(Dir *d, uint32_t entry) {
    int s = (int)((entry * 32) / SEC);
    if (d->dirty_lo < 0 || s < d->dirty_lo) d->dirty_lo = s;
    if (s > d->dirty_hi) d->dirty_hi = s;
}

static int dir_flush(Dir *d) {
    if (d->dirty_lo < 0) return F12_OK;
    for (int s = d->dirty_lo; s <= d->dirty_hi; ) {                  // grava trechos contiguos
        uint32_t base = dir_sec_lba(d, (uint32_t)s);
        int e = s + 1;
        while (e <= d->dirty_hi && dir_sec_lba(d, (uint32_t)e) == base + (uint32_t)(e - s)) e++;
        int rc = wr(base, (uint32_t)(e - s), d->buf + (uint32_t)s * SEC);
        if (rc) return rc;
        s = e;
    }
    d->dirty_lo = d->dirty_hi = -1;
    return F12_OK;
}

// Acrescenta um cluster (zerado) ao subdiretorio
static int dir_extend(Dir *d) {
    if (d->cluster == 0) return F12_ENOSPC;                          // a raiz tem tamanho fixo
    uint16_t nc;
    int rc = alloc_chain(1, &nc);
    if (rc) return rc;

    uint8_t *zero = (uint8_t *)kmalloc(I.cbytes);
    uint16_t *nchain = (uint16_t *)kmalloc((d->nclu + 1) * 2);
    uint8_t *nbuf = (uint8_t *)kmalloc(d->len + I.cbytes);
    if (!zero || !nchain || !nbuf) {
        if (zero)   kfree(zero);
        if (nchain) kfree(nchain);
        if (nbuf)   kfree(nbuf);
        free_chain(nc);
        return F12_ENOMEM;
    }
    mzero(zero, I.cbytes);
    rc = wr(cluster_lba(nc), I.spc, zero);
    kfree(zero);
    if (rc) { kfree(nchain); kfree(nbuf); free_chain(nc); return rc; }

    fat_set(d->chain[d->nclu - 1], nc);                              // liga ao fim da cadeia
    rc = fat_flush();
    if (rc) { kfree(nchain); kfree(nbuf); return rc; }

    mcopy(nchain, d->chain, d->nclu * 2);
    nchain[d->nclu] = nc;
    mcopy(nbuf, d->buf, d->len);
    mzero(nbuf + d->len, I.cbytes);
    kfree(d->chain); kfree(d->buf);
    d->chain = nchain; d->buf = nbuf;
    d->len += I.cbytes; d->nclu++;
    return F12_OK;
}

// ---------------------------------------------------------------- nomes
static char up(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }

static int valid_char(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return 1;
    if (c >= '0' && c <= '9') return 1;
    if (c >= 128) return 1;
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'': case '(': case ')':
    case '-': case '@': case '^': case '_': case '`': case '{': case '}': case '~': return 1;
    }
    return 0;
}

// "arq.txt" -> "ARQ     TXT"  (len = tamanho do componente)
static int to_83(const char *s, int len, uint8_t out[11]) {
    for (int i = 0; i < 11; i++) out[i] = ' ';
    if (len <= 0) return F12_EINVAL;
    if (len == 1 && s[0] == '.') { out[0] = '.'; return F12_OK; }
    if (len == 2 && s[0] == '.' && s[1] == '.') { out[0] = '.'; out[1] = '.'; return F12_OK; }

    int dot = -1;
    for (int i = 0; i < len; i++) if (s[i] == '.') dot = i;
    int nlen = dot < 0 ? len : dot;
    int elen = dot < 0 ? 0 : len - dot - 1;
    if (nlen < 1 || nlen > 8 || elen > 3) return F12_EINVAL;
    for (int i = 0; i < nlen; i++) {
        char c = up(s[i]);
        if (!valid_char((unsigned char)c)) return F12_EINVAL;
        out[i] = (uint8_t)c;
    }
    for (int i = 0; i < elen; i++) {
        char c = up(s[dot + 1 + i]);
        if (!valid_char((unsigned char)c)) return F12_EINVAL;
        out[8 + i] = (uint8_t)c;
    }
    if (out[0] == 0xE5) out[0] = 0x05;
    return F12_OK;
}

static void from_83(const uint8_t *e, char out[13]) {
    int p = 0;
    for (int i = 0; i < 8 && e[i] != ' '; i++) out[p++] = (char)(i == 0 && e[0] == 0x05 ? 0xE5 : e[i]);
    if (e[8] != ' ') {
        out[p++] = '.';
        for (int i = 8; i < 11 && e[i] != ' '; i++) out[p++] = (char)e[i];
    }
    out[p] = 0;
}

static int is_sep(char c) { return c == '/' || c == '\\'; }

// ---------------------------------------------------------------- entradas
static int is_lfn(const uint8_t *e)     { return (e[11] & 0x3F) == 0x0F; }
static int is_free_ent(const uint8_t *e) { return e[0] == 0x00 || e[0] == 0xE5; }

static uint16_t ent_cluster(const uint8_t *e) { return rd16(e + 26); }

// Procura (nome 8.3) entre arquivos e diretorios (sem rotulo de volume nem LFN)
static int dir_find(const Dir *d, const uint8_t name[11]) {
    uint32_t n = d->len / 32;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = d->buf + i * 32;
        if (e[0] == 0x00) break;
        if (e[0] == 0xE5 || is_lfn(e) || (e[11] & F12_ATTR_VOLUME)) continue;
        if (mcmp(e, name, 11) == 0) return (int)i;
    }
    return -1;
}

static void now_fat(uint16_t *date, uint16_t *time) {
    if (clock_fn) clock_fn(date, time);
    else { *date = (1 << 5) | 1; *time = 0; }      // 1980-01-01 00:00
}

// Resolve o caminho ate o diretorio que contem o ultimo componente.
//   *dir   = cluster do diretorio pai (0 = raiz)
//   leaf   = nome 8.3 do ultimo componente; *has_leaf = 0 se o caminho termina num diretorio
static int walk(const char *path, uint16_t *dir, uint8_t leaf[11], int *has_leaf) {
    uint16_t cur = cwd_cluster;
    const char *p = path ? path : "";
    const char *end = p;
    while (*end) end++;
    while (end > p && is_sep(end[-1])) end--;                // "A/B/" vale o mesmo que "A/B"
    *has_leaf = 0;
    if (is_sep(*p)) { cur = 0; while (p < end && is_sep(*p)) p++; }

    while (p < end) {
        const char *s = p;
        while (p < end && !is_sep(*p)) p++;
        int len = (int)(p - s);
        while (p < end && is_sep(*p)) p++;
        int last = (p >= end);

        uint8_t n83[11];
        int rc = to_83(s, len, n83);
        if (rc) return rc;

        if (n83[0] == '.' && n83[1] == ' ') continue;        // "." : fica onde esta
        if (n83[0] == '.' && n83[1] == '.') {                // ".." : sobe um nivel (na raiz, fica)
            if (cur == 0) continue;
            Dir d;
            rc = dir_load(cur, &d);
            if (rc) return rc;
            int idx = dir_find(&d, n83);
            if (idx < 0) { dir_free(&d); return F12_EFORMAT; }
            cur = ent_cluster(d.buf + (uint32_t)idx * 32);
            dir_free(&d);
            continue;
        }

        if (last) { for (int i = 0; i < 11; i++) leaf[i] = n83[i]; *has_leaf = 1; break; }

        Dir d;                                               // desce um nivel
        rc = dir_load(cur, &d);
        if (rc) return rc;
        int idx = dir_find(&d, n83);
        if (idx < 0) { dir_free(&d); return F12_ENOENT; }
        uint8_t *e = d.buf + (uint32_t)idx * 32;
        if (!(e[11] & F12_ATTR_DIR)) { dir_free(&d); return F12_ENOTDIR; }
        cur = ent_cluster(e);
        dir_free(&d);
    }
    *dir = cur;
    return F12_OK;
}

// Busca o ultimo componente e carrega o diretorio onde ele esta
typedef struct { Dir d; int idx; uint16_t parent; uint8_t leaf[11]; int has_leaf; } Loc;

static int locate(const char *path, Loc *l) {
    l->idx = -1;
    int rc = walk(path, &l->parent, l->leaf, &l->has_leaf);
    if (rc) return rc;
    rc = dir_load(l->parent, &l->d);
    if (rc) return rc;
    if (l->has_leaf) l->idx = dir_find(&l->d, l->leaf);
    return F12_OK;
}

static void entry_to_f12(const uint8_t *e, F12Entry *o) {
    from_83(e, o->name);
    o->attr = e[11];
    o->size = rd32(e + 28);
    o->date = rd16(e + 24);
    o->time = rd16(e + 22);
}

// ---------------------------------------------------------------- consulta
int f12_list(const char *path, int (*cb)(const F12Entry *, void *), void *ud) {
    int rc = begin();
    if (rc) return rc;

    uint16_t cluster = cwd_cluster;
    Loc l; l.d.buf = 0; l.d.chain = 0;
    int have_loc = 0;

    if (path && *path) {
        rc = locate(path, &l);
        if (rc) return finish(rc);
        have_loc = 1;
        if (l.has_leaf) {
            if (l.idx < 0) { dir_free(&l.d); return finish(F12_ENOENT); }
            uint8_t *e = l.d.buf + (uint32_t)l.idx * 32;
            if (!(e[11] & F12_ATTR_DIR)) { dir_free(&l.d); return finish(F12_ENOTDIR); }
            cluster = ent_cluster(e);
        } else cluster = l.parent;
    }
    Dir d;
    rc = dir_load(cluster, &d);
    if (have_loc) dir_free(&l.d);
    if (rc) return finish(rc);

    uint32_t n = d.len / 32;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = d.buf + i * 32;
        if (e[0] == 0x00) break;
        if (e[0] == 0xE5 || is_lfn(e) || (e[11] & F12_ATTR_VOLUME)) continue;
        F12Entry fe;
        entry_to_f12(e, &fe);
        if (cb(&fe, ud)) break;
    }
    dir_free(&d);
    return finish(F12_OK);
}

int f12_stat(const char *path, F12Entry *out) {
    int rc = begin();
    if (rc) return rc;
    Loc l;
    rc = locate(path, &l);
    if (rc) return finish(rc);
    if (!l.has_leaf) {                                       // "/" ou caminho terminando em diretorio
        mzero(out, sizeof(*out));
        out->name[0] = l.parent ? '.' : '/'; out->name[1] = 0;
        out->attr = F12_ATTR_DIR;
        dir_free(&l.d);
        return finish(F12_OK);
    }
    if (l.idx < 0) { dir_free(&l.d); return finish(F12_ENOENT); }
    entry_to_f12(l.d.buf + (uint32_t)l.idx * 32, out);
    dir_free(&l.d);
    return finish(F12_OK);
}

// ---------------------------------------------------------------- cd / pwd
// Remonta o caminho de exibicao subindo pelas entradas ".." ate a raiz, procurando em cada
// pai o nome do filho. Sem limite de profundidade alem do tamanho de cwd_path.
static void build_cwd_path(void) {
    char tmp[sizeof cwd_path];
    int pos = (int)sizeof tmp - 1;
    tmp[pos] = 0;
    uint16_t cur = cwd_cluster;
    for (int depth = 0; cur != 0 && depth < 64; depth++) {
        Dir d;
        if (dir_load(cur, &d)) break;
        uint16_t par = (d.len >= 64 && d.buf[32] == '.' && d.buf[33] == '.') ? rd16(d.buf + 32 + 26) : 0;
        dir_free(&d);
        Dir pd;
        if (dir_load(par, &pd)) break;
        char nm[13]; nm[0] = 0;
        for (uint32_t i = 0; i < pd.len / 32; i++) {
            const uint8_t *e = pd.buf + i * 32;
            if (e[0] == 0x00) break;
            if (e[0] == 0xE5 || is_lfn(e) || !(e[11] & F12_ATTR_DIR) || e[0] == '.') continue;
            if (ent_cluster(e) == cur) { from_83(e, nm); break; }
        }
        dir_free(&pd);
        int l = 0; while (nm[l]) l++;
        if (l == 0 || pos - l - 1 < 0) break;
        pos -= l; for (int k = 0; k < l; k++) tmp[pos + k] = nm[k];
        tmp[--pos] = '/';
        cur = par;
    }
    if (pos == (int)sizeof tmp - 1) { cwd_path[0] = '/'; cwd_path[1] = 0; return; }
    int n = 0;
    while (tmp[pos]) cwd_path[n++] = tmp[pos++];
    cwd_path[n] = 0;
}

int f12_cd(const char *path) {
    int rc = begin();
    if (rc) return rc;
    Loc l;
    rc = locate(path ? path : "", &l);
    if (rc) return finish(rc);
    uint16_t target = l.parent;
    if (l.has_leaf) {
        if (l.idx < 0) rc = F12_ENOENT;
        else if (!(l.d.buf[(uint32_t)l.idx * 32 + 11] & F12_ATTR_DIR)) rc = F12_ENOTDIR;
        else target = ent_cluster(l.d.buf + (uint32_t)l.idx * 32);
    }
    dir_free(&l.d);
    if (rc) return finish(rc);
    cwd_cluster = target;
    build_cwd_path();
    return finish(F12_OK);
}

void f12_pwd(char *buf, int n) {
    int i = 0;
    for (; i < n - 1 && cwd_path[i]; i++) buf[i] = cwd_path[i];
    if (i == 0 && n > 1) buf[i++] = '/';
    buf[i] = 0;
}

// ---------------------------------------------------------------- leitura de arquivo
int f12_read_file(const char *path, uint8_t **data, uint32_t *size) {
    int rc = begin();
    if (rc) return rc;
    Loc l;
    rc = locate(path, &l);
    if (rc) return finish(rc);
    if (!l.has_leaf || l.idx < 0) { dir_free(&l.d); return finish(F12_ENOENT); }
    const uint8_t *e = l.d.buf + (uint32_t)l.idx * 32;
    if (e[11] & F12_ATTR_DIR) { dir_free(&l.d); return finish(F12_EISDIR); }
    uint32_t sz = rd32(e + 28);
    uint32_t c  = ent_cluster(e);
    dir_free(&l.d);

    uint32_t ncl = (sz + I.cbytes - 1) / I.cbytes;
    uint8_t *buf = (uint8_t *)kmalloc(ncl * I.cbytes + 1);
    if (!buf) return finish(F12_ENOMEM);

    uint32_t done = 0;
    while (done < ncl) {
        if (c < 2 || c >= 0xFF7) { kfree(buf); return finish(F12_EFORMAT); }   // cadeia mais curta que o tamanho
        uint32_t run = 1;
        uint32_t next = fat_get(c);                            // sucessor do ultimo cluster do trecho
        while (done + run < ncl && !is_eoc(next) && next == c + run) {
            run++;
            next = fat_get(c + run - 1);
        }
        if (rd(cluster_lba(c), run * I.spc, buf + done * I.cbytes) != 0) { kfree(buf); return finish(F12_EIO); }
        done += run;
        c = next;
    }
    buf[sz] = 0;
    *data = buf;
    *size = sz;
    return finish(F12_OK);
}

// ---------------------------------------------------------------- gravacao
// Grava 'size' bytes nos clusters da cadeia que comeca em 'first' (trechos contiguos de uma vez)
static int write_chain(uint16_t first, const uint8_t *data, uint32_t size) {
    uint32_t c = first, left = size;
    uint8_t tail[SEC];
    while (left > 0) {
        if (c < 2 || c >= 0xFF7) return F12_EFORMAT;
        uint32_t run = 1;
        uint32_t next = fat_get(c);
        uint32_t need = (left + I.cbytes - 1) / I.cbytes;                 // clusters que ainda faltam
        while (run < need && !is_eoc(next) && next == c + run) {
            run++;
            next = fat_get(c + run - 1);
        }
        uint32_t secs_run  = run * I.spc;
        uint32_t full_secs = left / SEC;
        if (full_secs > secs_run) full_secs = secs_run;
        if (full_secs) {
            int rc = wr(cluster_lba(c), full_secs, data);
            if (rc) return rc;
        }
        uint32_t bytes = full_secs * SEC;
        if (bytes < left && full_secs < secs_run) {                       // ultimo setor, parcial
            uint32_t part = left - bytes;
            mzero(tail, SEC);
            mcopy(tail, data + bytes, part);
            int rc = wr(cluster_lba(c) + full_secs, 1, tail);
            if (rc) return rc;
            bytes += part;
        }
        data += bytes;
        left -= bytes;
        c = next;
    }
    return F12_OK;
}

// Procura uma entrada livre; amplia o subdiretorio se estiver cheio. Devolve o indice ou <0.
static int dir_slot(Dir *d) {
    uint32_t n = d->len / 32;
    for (uint32_t i = 0; i < n; i++) if (is_free_ent(d->buf + i * 32)) return (int)i;
    int rc = dir_extend(d);
    if (rc) return rc;                                                    // raiz cheia: F12_ENOSPC
    return (int)n;
}

static void fill_entry(uint8_t *e, const uint8_t name[11], uint8_t attr, uint16_t cluster, uint32_t size) {
    uint16_t date, time;
    now_fat(&date, &time);
    mzero(e, 32);
    mcopy(e, name, 11);
    e[11] = attr;
    wr16(e + 14, time); wr16(e + 16, date);          // criacao
    wr16(e + 18, date);                              // ultimo acesso
    wr16(e + 22, time); wr16(e + 24, date);          // modificacao
    wr16(e + 26, cluster);
    wr32(e + 28, size);
}

// Marca como apagada a entrada 'idx' e as entradas de nome longo (LFN) logo antes dela
static void kill_entry(Dir *d, uint32_t idx) {
    d->buf[idx * 32] = 0xE5;
    dir_mark(d, idx);
    while (idx > 0) {
        uint8_t *p = d->buf + (idx - 1) * 32;
        if (p[0] == 0xE5 || p[0] == 0x00 || !is_lfn(p)) break;
        p[0] = 0xE5;
        idx--;
        dir_mark(d, idx);
    }
}

int f12_write_file(const char *path, const uint8_t *data, uint32_t size) {
    int rc = begin();
    if (rc) return rc;
    Loc l;
    rc = locate(path, &l);
    if (rc) return finish(rc);
    if (!l.has_leaf) { dir_free(&l.d); return finish(F12_EINVAL); }
    if (l.leaf[0] == '.') { dir_free(&l.d); return finish(F12_EINVAL); }

    uint32_t old_first = 0, old_clusters = 0;
    uint8_t keep_attr = 0, keep_crt[5] = {0, 0, 0, 0, 0}; int have_keep = 0;
    if (l.idx >= 0) {
        uint8_t *e = l.d.buf + (uint32_t)l.idx * 32;
        if (e[11] & F12_ATTR_DIR) { dir_free(&l.d); return finish(F12_EISDIR); }
        if (e[11] & F12_ATTR_RO)  { dir_free(&l.d); return finish(F12_EROFS); }
        keep_attr = (uint8_t)(e[11] & (F12_ATTR_HIDDEN | F12_ATTR_SYSTEM));
        for (int k = 0; k < 5; k++) keep_crt[k] = e[13 + k];
        have_keep = 1;
        old_first = ent_cluster(e);
        for (uint32_t c = old_first, g = 0; c >= 2 && c < 0xFF7 && g <= I.nclust; g++) { old_clusters++; c = fat_get(c); }
    }

    uint32_t need = (size + I.cbytes - 1) / I.cbytes;
    if (need > free_count() + old_clusters) { dir_free(&l.d); return finish(F12_ENOSPC); }

    // entrada de diretorio: reserva antes de mexer na FAT (o diretorio raiz pode estar cheio)
    int slot = l.idx;
    if (slot < 0) {
        slot = dir_slot(&l.d);
        if (slot < 0) { dir_free(&l.d); return finish(slot); }
    }

    // libera a cadeia antiga na copia em RAM e aloca a nova
    if (old_first) free_chain(old_first);
    uint16_t first = 0;
    if (need) {
        rc = alloc_chain(need, &first);
        if (rc) { dir_free(&l.d); f12_unmount(); return finish(rc); }  // a FAT em RAM mudou: recarrega no proximo uso
    }

    // dados -> FAT -> diretorio
    if (need) {
        rc = write_chain(first, data, size);
        if (rc) { dir_free(&l.d); f12_unmount(); return finish(rc); }
    }
    rc = fat_flush();
    if (rc) { dir_free(&l.d); f12_unmount(); return finish(rc); }

    uint8_t *e = l.d.buf + (uint32_t)slot * 32;
    fill_entry(e, l.leaf, (uint8_t)(F12_ATTR_ARCH | keep_attr), first, size);
    if (have_keep) for (int k = 0; k < 5; k++) e[13 + k] = keep_crt[k];     // mantem a data de criacao
    dir_mark(&l.d, (uint32_t)slot);
    rc = dir_flush(&l.d);
    dir_free(&l.d);
    if (rc) f12_unmount();
    return finish(rc);
}

int f12_delete(const char *path) {
    int rc = begin();
    if (rc) return rc;
    Loc l;
    rc = locate(path, &l);
    if (rc) return finish(rc);
    if (!l.has_leaf || l.idx < 0) { dir_free(&l.d); return finish(F12_ENOENT); }
    uint8_t *e = l.d.buf + (uint32_t)l.idx * 32;
    if (e[11] & F12_ATTR_DIR) { dir_free(&l.d); return finish(F12_EISDIR); }
    if (e[11] & F12_ATTR_RO)  { dir_free(&l.d); return finish(F12_EROFS); }
    uint32_t first = ent_cluster(e);

    kill_entry(&l.d, (uint32_t)l.idx);
    rc = dir_flush(&l.d);                                    // diretorio primeiro, depois a FAT
    dir_free(&l.d);
    if (rc) { f12_unmount(); return finish(rc); }
    if (first) free_chain(first);
    rc = fat_flush();
    if (rc) f12_unmount();
    return finish(rc);
}

int f12_mkdir(const char *path) {
    int rc = begin();
    if (rc) return rc;
    Loc l;
    rc = locate(path, &l);
    if (rc) return finish(rc);
    if (!l.has_leaf || l.leaf[0] == '.') { dir_free(&l.d); return finish(F12_EINVAL); }
    if (l.idx >= 0) { dir_free(&l.d); return finish(F12_EEXIST); }

    int slot = dir_slot(&l.d);
    if (slot < 0) { dir_free(&l.d); return finish(slot); }

    uint16_t nc;
    rc = alloc_chain(1, &nc);
    if (rc) { dir_free(&l.d); return finish(rc); }

    uint8_t *blk = (uint8_t *)kmalloc(I.cbytes);
    if (!blk) { free_chain(nc); dir_free(&l.d); return finish(F12_ENOMEM); }
    mzero(blk, I.cbytes);
    static const uint8_t dot[11]    = { '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
    static const uint8_t dotdot[11] = { '.', '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
    fill_entry(blk,      dot,    F12_ATTR_DIR, nc,        0);
    fill_entry(blk + 32, dotdot, F12_ATTR_DIR, l.parent,  0);      // 0 = raiz
    rc = wr(cluster_lba(nc), I.spc, blk);
    kfree(blk);
    if (rc) { dir_free(&l.d); f12_unmount(); return finish(rc); }

    rc = fat_flush();
    if (rc) { dir_free(&l.d); f12_unmount(); return finish(rc); }

    fill_entry(l.d.buf + (uint32_t)slot * 32, l.leaf, F12_ATTR_DIR, nc, 0);
    dir_mark(&l.d, (uint32_t)slot);
    rc = dir_flush(&l.d);
    dir_free(&l.d);
    if (rc) f12_unmount();
    return finish(rc);
}

int f12_rmdir(const char *path) {
    int rc = begin();
    if (rc) return rc;
    Loc l;
    rc = locate(path, &l);
    if (rc) return finish(rc);
    if (!l.has_leaf || l.idx < 0 || l.leaf[0] == '.') { dir_free(&l.d); return finish(l.has_leaf && l.leaf[0] == '.' ? F12_EINVAL : F12_ENOENT); }
    uint8_t *e = l.d.buf + (uint32_t)l.idx * 32;
    if (!(e[11] & F12_ATTR_DIR)) { dir_free(&l.d); return finish(F12_ENOTDIR); }
    uint16_t target = ent_cluster(e);
    if (target == cwd_cluster) { dir_free(&l.d); return finish(F12_EBUSY); }

    Dir sub;
    rc = dir_load(target, &sub);
    if (rc) { dir_free(&l.d); return finish(rc); }
    uint32_t n = sub.len / 32;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *se = sub.buf + i * 32;
        if (se[0] == 0x00) break;
        if (se[0] == 0xE5) continue;
        if (se[0] == '.' && (se[1] == ' ' || (se[1] == '.' && se[2] == ' '))) continue;   // "." e ".."
        dir_free(&sub); dir_free(&l.d);
        return finish(F12_ENOTEMPTY);
    }
    dir_free(&sub);

    kill_entry(&l.d, (uint32_t)l.idx);
    rc = dir_flush(&l.d);
    dir_free(&l.d);
    if (rc) { f12_unmount(); return finish(rc); }
    free_chain(target);
    rc = fat_flush();
    if (rc) f12_unmount();
    return finish(rc);
}

int f12_rename(const char *from, const char *to) {
    int rc = begin();
    if (rc) return rc;
    Loc a, b;
    rc = locate(from, &a);
    if (rc) return finish(rc);
    if (!a.has_leaf || a.idx < 0 || a.leaf[0] == '.') { dir_free(&a.d); return finish(F12_ENOENT); }
    rc = locate(to, &b);
    if (rc) { dir_free(&a.d); return finish(rc); }
    if (!b.has_leaf || b.leaf[0] == '.') { dir_free(&a.d); dir_free(&b.d); return finish(F12_EINVAL); }
    if (b.parent != a.parent) { dir_free(&a.d); dir_free(&b.d); return finish(F12_EINVAL); }   // so no mesmo diretorio
    if (b.idx >= 0) {                                        // inclusive renomear para o mesmo nome
        dir_free(&a.d); dir_free(&b.d); return finish(F12_EEXIST);
    }
    dir_free(&b.d);

    uint8_t *e = a.d.buf + (uint32_t)a.idx * 32;
    // as entradas de nome longo ficariam com o nome antigo: removemos
    uint32_t idx = (uint32_t)a.idx;
    while (idx > 0) {
        uint8_t *p = a.d.buf + (idx - 1) * 32;
        if (p[0] == 0xE5 || p[0] == 0x00 || !is_lfn(p)) break;
        p[0] = 0xE5; idx--; dir_mark(&a.d, idx);
    }
    mcopy(e, b.leaf, 11);
    dir_mark(&a.d, (uint32_t)a.idx);
    rc = dir_flush(&a.d);
    dir_free(&a.d);
    if (rc) f12_unmount();
    return finish(rc);
}

// ---------------------------------------------------------------- formatar (rapido)
// Escreve boot sector, as duas FATs e a raiz vazias; os dados antigos ficam (inacessiveis).
// Nao faz formatacao fisica das trilhas: o disquete precisa ja estar formatado.
typedef struct { uint32_t total; uint8_t spc; uint16_t root_ents; uint16_t fat_secs; uint8_t media; uint16_t spt; uint8_t heads; } F12Std;
static const F12Std std_formats[] = {
    {  720, 2, 112, 2, 0xFD,  9, 2 },    // 360K
    { 1440, 2, 112, 3, 0xF9,  9, 2 },    // 720K
    { 2400, 1, 224, 7, 0xF9, 15, 2 },    // 1.2M
    { 2880, 1, 224, 9, 0xF0, 18, 2 },    // 1.44M
    { 5760, 2, 240, 9, 0xF0, 36, 2 },    // 2.88M
};

int f12_format(uint32_t total_kb, const char *label) {
    if (!dev) return F12_ENODISK;
    const F12Std *f = 0;
    for (unsigned i = 0; i < sizeof std_formats / sizeof std_formats[0]; i++)
        if (std_formats[i].total == total_kb * 2) f = &std_formats[i];
    if (!f) return F12_EINVAL;

    if (dev->hold) dev->hold(1);
    f12_unmount();
    if (dev->geometry) dev->geometry((uint8_t)f->spt, f->heads, f->total);

    uint32_t root_secs = ((uint32_t)f->root_ents * 32 + SEC - 1) / SEC;
    uint32_t fat_bytes_n = (uint32_t)f->fat_secs * SEC;
    uint8_t *z = (uint8_t *)kmalloc(SEC * 2 > fat_bytes_n ? SEC * 2 : fat_bytes_n);
    uint8_t *bs = (uint8_t *)kmalloc(SEC);
    if (!z || !bs) { if (z) kfree(z); if (bs) kfree(bs); if (dev->hold) dev->hold(0); return F12_ENOMEM; }

    // ---- boot sector
    mzero(bs, SEC);
    bs[0] = 0xEB; bs[1] = 0x3C; bs[2] = 0x90;
    mcopy(bs + 3, "FRSDOS  ", 8);
    wr16(bs + 11, SEC); bs[13] = f->spc; wr16(bs + 14, 1); bs[16] = 2;
    wr16(bs + 17, f->root_ents); wr16(bs + 19, (uint16_t)f->total); bs[21] = f->media;
    wr16(bs + 22, f->fat_secs); wr16(bs + 24, f->spt); wr16(bs + 26, f->heads);
    bs[38] = 0x29;
    uint16_t d, t; if (clock_fn) clock_fn(&d, &t); else { d = 0x21; t = 0; }
    wr32(bs + 39, ((uint32_t)d << 16) | t);                       // numero de serie
    int ll = 0;
    for (int i = 0; i < 11; i++) {
        char c = (label && label[ll]) ? label[ll++] : ' ';
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        bs[43 + i] = (uint8_t)c;
    }
    mcopy(bs + 54, "FAT12   ", 8);
    bs[0x3E] = 0xF4; bs[0x3F] = 0xEB; bs[0x40] = 0xFD;            // hlt; jmp -3 (nao e disco de boot)
    bs[510] = 0x55; bs[511] = 0xAA;

    int rc = F12_OK;
    rc = wr(0, 1, bs);

    // ---- FATs: media, FF, FF e o resto zero
    if (rc == F12_OK) {
        mzero(z, fat_bytes_n);
        z[0] = f->media; z[1] = 0xFF; z[2] = 0xFF;
        for (int k = 0; k < 2 && rc == F12_OK; k++)
            rc = wr(1 + (uint32_t)k * f->fat_secs, f->fat_secs, z);
    }
    // ---- raiz vazia (com o rotulo de volume, se foi dado)
    if (rc == F12_OK) {
        uint32_t lba = 1 + 2u * f->fat_secs;
        mzero(z, SEC);
        if (label && label[0]) {
            for (int i = 0; i < 11; i++) z[i] = bs[43 + i];
            z[11] = F12_ATTR_VOLUME;
            wr16(z + 22, t); wr16(z + 24, d);
        }
        for (uint32_t i = 0; i < root_secs && rc == F12_OK; i++) {
            rc = wr(lba + i, 1, z);
            if (i == 0) mzero(z, SEC);
        }
    }
    kfree(z); kfree(bs);
    if (dev->hold) dev->hold(0);
    return rc;
}
