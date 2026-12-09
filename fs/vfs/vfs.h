// vfs.h - sistema de unidades (A:, C:, H:...) com uma interface unica para todos os sistemas de arquivos.
//
// Unidades:
//   A:  disquete (FAT12, troca automatica)        C:  disco do sistema (FRFS, persistente)
//   H:  memoria RAM (FRFS em RAM, some ao reiniciar)
//   B:  segundo disquete (so aparece se a BIOS enxerga um segundo drive)
//
// Caminhos (sempre com barra normal "/"):
//   "C:/docs/a.txt"   unidade + caminho absoluto          "/docs/a.txt"   raiz da unidade ativa
//   "A:a.txt"         relativo a pasta atual do A:        "docs/a.txt"    relativo a pasta atual da ativa
//   "A:"              a pasta atual do A:                  ".." e "."      como em qualquer lugar
// Cada unidade guarda a sua propria pasta atual (como no DOS).
//
// Codigos de retorno: 0 = ok, negativo = erro (vfs_strerror() traduz).
#ifndef VFS_H
#define VFS_H
#include <stdint.h>

#define VFS_OK          0
#define VFS_EIO        -1    // erro de leitura/gravacao
#define VFS_ENOENT     -2    // nao existe
#define VFS_EEXIST     -3    // ja existe
#define VFS_ENOSPC     -4    // sem espaco
#define VFS_EINVAL     -5    // nome invalido
#define VFS_ENOTDIR    -6    // nao e pasta
#define VFS_EISDIR     -7    // e pasta
#define VFS_ENOTEMPTY  -8    // pasta nao vazia
#define VFS_EFORMAT    -9    // formato desconhecido / danificado
#define VFS_ENOMEM    -10
#define VFS_EROFS     -11    // protegido contra gravacao
#define VFS_ENODISK   -12    // sem disquete
#define VFS_EBUSY     -13    // pasta em uso (e a pasta atual)
#define VFS_EUNSUP    -14    // essa unidade nao faz isso
#define VFS_ENODRIVE  -15    // unidade nao existe
#define VFS_ESYSDISK  -16    // o drive e o disco do sistema (boot por disquete): use C:
#define VFS_ESAME     -17    // origem e destino sao o mesmo arquivo

const char *vfs_strerror(int code);

typedef struct {
    char     name[13];       // "NOME.EXT" (ou so "NOME" para pastas)
    uint8_t  is_dir;
    uint32_t size;
    uint16_t date, time;     // formato FAT; 0 se a unidade nao guarda data
} vfs_ent_t;

typedef struct {
    char     label[12];
    char     fstype[8];      // "FAT12", "FRFS", "RAM"
    uint32_t total_kb, free_kb;
} vfs_info_t;

// ---- Operacoes de uma unidade. Cada sistema de arquivos preenche a sua tabela. ----
// 'path' ja chega sem o "X:" e com "/" como separador: comeca com "/" = absoluto,
// vazio = pasta atual da unidade, senao relativo a pasta atual.
typedef struct {
    char        letter;
    const char *desc;                                       // "disquete", "disco do sistema", ...
    int  (*ready)(void);                                    // 0 = pronta (monta/anexa se precisar)
    int  (*list)(const char *path, int (*cb)(const vfs_ent_t *, void *), void *ud);
    int  (*stat)(const char *path, vfs_ent_t *e);
    // data: ponteiro com o conteudo (sempre ha um '\0' depois de size bytes). release != 0 =
    // quem chamou deve passar para vfs_release() quando acabar; release == 0 = memoria da
    // propria unidade, valida so ate a proxima operacao nela.
    int  (*read)(const char *path, const uint8_t **data, uint32_t *size, void **release);
    int  (*write)(const char *path, const uint8_t *data, uint32_t size);
    int  (*del)(const char *path);                          // arquivo
    int  (*mkdir)(const char *path);
    int  (*rmdir)(const char *path);                        // pasta vazia
    int  (*rename)(const char *from, const char *to);       // mesma pasta
    int  (*cd)(const char *path);
    void (*pwd)(char *buf, int n);                          // "/A/B" ("/" na raiz)
    int  (*info)(vfs_info_t *out);
    int  (*format)(void);                                   // 0 ou VFS_EUNSUP
    int  (*sbegin)(const char *path);                       // gravacao em partes (wget)
    int  (*sappend)(const uint8_t *data, uint32_t len);
    int  (*send)(void);
    void (*sabort)(void);
} vfs_drive_t;

// Cada sistema de arquivos exporta a sua unidade (preenchidas em vfs_frfs.c e vfs_fat.c)
extern const vfs_drive_t vfs_drive_ram;       // H:
extern const vfs_drive_t vfs_drive_disk;      // C:
extern const vfs_drive_t vfs_drive_floppy;    // A:
extern const vfs_drive_t vfs_drive_floppy_b;  // B: (so e registrada se o PC tem um segundo drive)

// ---- Inicializacao e escolha da unidade ativa ----
void vfs_init(void);                          // depois de fs_init() e fsd_init_at()
char vfs_active(void);
int  vfs_set_active(char letter);             // 0 ou erro (unidade nao existe / sem disquete)
int  vfs_drive_exists(char letter);
int  vfs_drive_count(void);
char vfs_drive_letter(int i);                 // i-esima unidade registrada (ordem A, B, C...)
const char *vfs_drive_desc(char letter);

// ---- Operacoes por caminho (aceitam "X:/..." como descrito acima) ----
int  vfs_listdir(const char *path, int (*cb)(const vfs_ent_t *, void *), void *ud);
int  vfs_stat(const char *path, vfs_ent_t *e);
int  vfs_load(const char *path, const uint8_t **data, uint32_t *size, void **release);
void vfs_release(void *release);
int  vfs_save(const char *path, const void *data, uint32_t size);
int  vfs_remove(const char *path);            // arquivo
int  vfs_mkdir(const char *path);
int  vfs_rmdir(const char *path);             // pasta vazia
int  vfs_remove_tree(const char *path);       // pasta com tudo dentro
int  vfs_rename(const char *from, const char *to);
int  vfs_copy(const char *from, const char *to);   // entre unidades; 'to' pode ser uma pasta
int  vfs_move(const char *from, const char *to);
int  vfs_chdir(const char *path);             // muda a pasta da unidade do caminho (nao a ativa)
int  vfs_getcwd(char drive, char *buf, int n);// "/A/B" da unidade ('\0' = ativa)
int  vfs_info(char drive, vfs_info_t *out);   // '\0' = ativa
int  vfs_format(char drive);
int  vfs_canon(const char *path, char *letter, char *out, int outn);   // caminho absoluto normalizado

// Gravacao em partes (so uma por vez)
int  vfs_stream_begin(const char *path);
int  vfs_stream_append(const uint8_t *data, uint32_t len);
int  vfs_stream_end(void);
void vfs_stream_abort(void);

// ---- Ajudas de nome (sem mexer em disco) ----
// Primeira palavra de 'in' (ate o espaco); se nao tem extensao, poe ".ext". 0 ou VFS_EINVAL.
int  vfs_default_ext(const char *in, const char *ext, char *out, int n);
// Troca/poe a extensao: "a/b.asm", "bin" -> "a/b.bin"
int  vfs_change_ext(const char *in, const char *ext, char *out, int n);

// ---- Compatibilidade (nome + extensao na pasta atual da unidade ativa) ----
// vfs_read devolve texto terminado em '\0', valido ate a proxima chamada (nao liberar).
const char *vfs_read(const char *name, const char *ext);
int         vfs_write(const char *name, const char *ext, const char *data, uint32_t size);
int         vfs_delete(const char *name, const char *ext, int is_dir);

#endif
