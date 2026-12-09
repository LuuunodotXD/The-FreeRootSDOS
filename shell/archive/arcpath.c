// arcpath.c - ajuda comum do tar e do zip: caminho de destino em 8.3 e criacao das pastas.
#include <stdint.h>
#include "arcpath.h"
#include "vfs.h"

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void scopy(char *d, const char *s, int n) { int i = 0; while (s[i] && i < n - 1) { d[i] = s[i]; i++; } d[i] = 0; }

// Encurta um pedaco de caminho pra caber em 8.3; devolve 1 se mudou
static int fit83(const char *in, char *out) {
    int n = slen(in), dot = -1, o = 0, changed = 0;
    for (int i = 1; i < n; i++) if (in[i] == '.') dot = i;
    int bl = dot >= 0 ? dot : n;
    for (int i = 0; i < bl; i++) {
        char c = in[i];
        if (c == '.' ) c = '_';
        if (c <= ' ' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c = '_';
        if (o < 8) out[o++] = c; else changed = 1;
        if (c != in[i]) changed = 1;
    }
    if (dot >= 0 && dot + 1 < n) {
        out[o++] = '.';
        int e = 0;
        for (int i = dot + 1; i < n; i++) {
            char c = in[i];
            if (c <= ' ' || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || c == '.') c = '_';
            if (e < 3) { out[o++] = c; e++; } else changed = 1;
            if (c != in[i]) changed = 1;
        }
    } else if (dot >= 0) changed = 1;
    out[o] = 0;
    return changed;
}

// Converte o nome guardado no arquivo (tar/zip) em caminho de destino, ja em 8.3.
int apath_make(apath_t *x, const char *name, char *out, int outn) {
    int o = 0;
    if (x->dest[0]) { o = slen(x->dest); scopy(out, x->dest, outn); }
    const char *p = name;
    while (*p) {
        char comp[64]; int c = 0;
        while (*p == '/') p++;
        if (!*p) break;
        while (*p && *p != '/') { if (c < 63) comp[c++] = *p; p++; }
        comp[c] = 0;
        if (comp[0] == '.' && !comp[1]) continue;
        if (comp[0] == '.' && comp[1] == '.' && !comp[2]) { x->emsg = "caminho perigoso no arquivo (..)"; return -1; }
        char f[16];
        if (fit83(comp, f)) x->adjusted++;
        int fl = slen(f);
        if (o + fl + 2 >= outn) { x->emsg = "caminho comprido demais"; return -1; }
        if (o) out[o++] = '/';
        for (int i = 0; i < fl; i++) out[o++] = f[i];
        out[o] = 0;
    }
    if (!o) { x->emsg = "nome vazio no arquivo"; return -1; }
    return 0;
}

// cria as pastas do caminho (so as de cima quando is_dir == 0)
int apath_parents(apath_t *x, const char *path, int is_dir) {
    char tmp[128];
    int n = slen(path);
    for (int i = 0; i <= n; i++) {
        int last = (path[i] == 0);
        if (path[i] == '/' || (last && is_dir)) {
            if (i == 0) continue;
            for (int k = 0; k < i; k++) tmp[k] = path[k];
            tmp[i] = 0;
            if (path[i - 1] == ':') continue;
            int same = 1;
            { int k = 0; while (tmp[k] || x->lastdir[k]) { if (tmp[k] != x->lastdir[k]) { same = 0; break; } k++; } }
            if (same) continue;
            int rc = vfs_mkdir(tmp);
            if (rc < 0 && rc != VFS_EEXIST) { x->verr = rc; return -1; }
            scopy(x->lastdir, tmp, 128);
        }
    }
    return 0;
}


// Garante a pasta de destino. A raiz de uma unidade FAT nao aceita mkdir (devolve "nome invalido"),
// entao ela e uma pasta que ja existe e nao tem o que criar. O mesmo vale pra qualquer pasta que ja esteja la.
int apath_ensure_dest(const char *dest) {
    int n = slen(dest);
    if (n == 0) return 0;
    if (n == 2 && dest[1] == ':') return 0;
    if (n == 3 && dest[1] == ':' && dest[2] == '/') return 0;
    int rc = vfs_mkdir(dest);
    if (rc >= 0 || rc == VFS_EEXIST) return 0;
    vfs_ent_t e;
    if (vfs_stat(dest, &e) >= 0 && e.is_dir) return 0;   // ja existe, o driver so reclamou de outro jeito
    return rc;
}
