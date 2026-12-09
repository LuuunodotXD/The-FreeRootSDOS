#ifndef FS_DISK_H
#define FS_DISK_H

#include <stdint.h>

extern uint32_t fsd_base_lba;

#define FSD_SECTOR_SB      (fsd_base_lba + 0)
#define FSD_SECTOR_TABLE   (fsd_base_lba + 1)
#define FSD_SECTOR_DATA    (fsd_base_lba + 17)
// Setores de dados = FS_SECS do build (2048) menos 1 do superbloco e 16 da tabela.
// Se mudar FS_SECS no build.sh/crossb.sh, ajuste aqui tambem (maximo 4064 por causa do bitmap).
#define FSD_DATA_SECTORS   2031

#define FSD_MAGIC          0x46524453u
#define FSD_MAX            64
#define FSD_ROOT           0
#define FSD_NAME_LEN       8
#define FSD_EXT_LEN        3

#define FSD_FREE  0
#define FSD_FILE  1
#define FSD_DIR   2

typedef struct {
    uint8_t  type;
    uint8_t  parent;
    char     name[9];
    char     ext[4];
    uint32_t size;
    uint16_t start_sec;   // setor relativo a FSD_SECTOR_DATA
    uint16_t num_secs;
    uint8_t  pad[2];
} __attribute__((packed)) fsd_entry_t;

void        fsd_init(void);
void        fsd_init_at(uint32_t lba);   // ← novo
uint8_t     fsd_cwd(void);
void        fsd_set_cwd(uint8_t idx);
const char *fsd_cwd_name(void);
void        fsd_cwd_path(char *buf, int maxlen);
int         fsd_cd(const char *name);
int         fsd_mkdir(const char *name);
int         fsd_write(const char *name, const char *ext,
                      const char *content, uint32_t size);
int         fsd_write_in(uint8_t dir, const char *name, const char *ext,
                         const char *content, uint32_t size);
// Gravacao em partes (sem ter o arquivo todo na RAM). Devolvem >= 0 se deu certo.
// begin -> append (quantas vezes quiser) -> end. Se algo falhar, o end() desfaz tudo e
// o arquivo antigo (se havia) continua intacto. abort() desiste no meio.
int         fsd_stream_begin(const char *name, const char *ext);
int         fsd_stream_append(const char *data, uint32_t len);
int         fsd_stream_end(void);
void        fsd_stream_abort(void);

// Retorna ponteiro para o conteúdo (cache em RAM, terminado em '\\0'); 0 se não existe/vazio.
// NÃO precisa liberar: kfree() nele é ignorado. Válido até o arquivo ser regravado ou
// apagado, o disco remontado, fsd_cache_flush(), ou falta de memória (descarta o mais antigo).
const char *fsd_read(const char *name, const char *ext);
const char *fsd_read_idx(int idx);
void        fsd_kfree_read(const char *p);   // opcional (no-op)
void        fsd_cache_flush(void);           // descarta o cache (ex.: ao voltar ao prompt)
int         fsd_delete(const char *name, const char *ext, int is_dir);
int         fsd_rename(const char *name, const char *ext,
                       const char *newname, const char *newext);
void        fsd_format(void);
fsd_entry_t *fsd_table(void);
int         fsd_max(void);
void        fsd_split(const char *input, char *name, char *ext);

#endif
