#ifndef FS_H
#define FS_H

#include <stdint.h>

#define FS_NAME_LEN   8
#define FS_EXT_LEN    3
#define FS_MAX        256   // total de entradas (arquivos + diretórios)
                            // NAO passar de 256: parent/cwd sao uint8_t (indices 0..255)
#define FS_ROOT       0    // índice da raiz
typedef char fs_max_cabe_em_uint8[(FS_MAX <= 256) ? 1 : -1];   // erro de compilação se FS_MAX > 256

#define FS_FREE  0
#define FS_FILE  1
#define FS_DIR   2

typedef struct {
    uint8_t  type;                   // FS_FREE / FS_FILE / FS_DIR
    uint8_t  parent;                 // índice do diretório pai (0 = raiz)
    char     name[FS_NAME_LEN + 1]; // minúsculo p/ arquivos, MAIÚSCULO p/ dirs
    char     ext [FS_EXT_LEN  + 1]; // vazio para dirs
    char    *data;                   // conteúdo (kmalloc), null para dirs
    uint32_t size;
} fs_entry_t;

// Inicializa o FS
void        fs_init(void);

// Navegação
uint8_t     fs_cwd(void);
void        fs_set_cwd(uint8_t idx);            // índice do dir corrente
const char *fs_cwd_name(void);       // nome do dir corrente ("" se raiz)
void        fs_cwd_path(char *buf, int maxlen);  // ← linha nova: "DIR/SUBDIR"
int         fs_cd(const char *name); // 0 ok, -1 não existe

// Operações
int  fs_mkdir (const char *name);
int  fs_write (const char *name, const char *ext,
               const char *content, uint32_t size);
int  fs_write_in(uint8_t dir, const char *name, const char *ext,
                 const char *content, uint32_t size); // grava em dir específico
// Gravacao em partes (wget). begin -> append... -> end; abort() desiste. >= 0 = ok.
int  fs_stream_begin(const char *name, const char *ext);
int  fs_stream_append(const char *data, uint32_t len);
int  fs_stream_end(void);
void fs_stream_abort(void);
// Retorna ponteiro INTERNO, valido ate o proximo fs_write/fs_delete desse arquivo.
// Nao precisa liberar; kfree() nele e ignorado (bloco pinned). fs_kfree_read e opcional.
const char *fs_read(const char *name, const char *ext);
void        fs_kfree_read(const char *p);
int  fs_delete(const char *name, const char *ext, int is_dir);
int  fs_rename(const char *name,    const char *ext,
               const char *newname, const char *newext);
void fs_format(void);

// Acesso à tabela (para dir e copy no shell)
fs_entry_t *fs_table(void);
int         fs_max(void);

// Utilitário: separa "readme.txt" → name="readme" ext="txt"
void fs_split(const char *input, char *name, char *ext);

#endif
