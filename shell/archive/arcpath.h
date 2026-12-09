#ifndef ARCPATH_H
#define ARCPATH_H

// Estado de uma extracao (tar ou zip). Zere tudo antes de usar e preencha 'dest'.
typedef struct {
    char dest[100];        // pasta de destino ("" = pasta atual)
    char lastdir[128];     // ultima pasta criada (evita repetir mkdir)
    int  adjusted;         // quantos nomes foram encurtados pra 8.3
    const char *emsg;      // texto do erro (quando a funcao devolve -1)
    int  verr;             // codigo do vfs (quando devolve -2)
} apath_t;

// nome do arquivo -> caminho de destino em 8.3. 0 = ok, -1 = nome ruim (veja emsg)
int apath_make(apath_t *x, const char *name, char *out, int outn);
// cria as pastas do caminho (so as de cima quando is_dir == 0). 0 = ok, -1 = erro (veja verr)
int apath_parents(apath_t *x, const char *path, int is_dir);

// garante que a pasta de destino existe (cria se faltar). Raiz da unidade ("A:" ou "A:/") conta como pronta.
// 0 = ok, negativo = erro do vfs
int apath_ensure_dest(const char *dest);

#endif
