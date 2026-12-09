// fat12.h - leitura e gravacao de FAT12 (disquetes de 360K a 2.88M, e imagens .img)
//
// Independente de hardware: quem usa fornece as funcoes de leitura/gravacao de setores.
// Nomes 8.3 (maiusculos). Nomes longos (VFAT) sao ignorados na listagem e, ao apagar ou
// renomear, as entradas longas do arquivo sao removidas junto.
#ifndef FAT12_H
#define FAT12_H
#include <stdint.h>

// ---- codigos de retorno (negativos) ----
#define F12_OK         0
#define F12_EIO       -1    // erro de leitura/gravacao
#define F12_ENOENT    -2    // nao existe
#define F12_EEXIST    -3    // ja existe
#define F12_ENOSPC    -4    // sem espaco (disco ou diretorio raiz cheio)
#define F12_EINVAL    -5    // nome invalido
#define F12_ENOTDIR   -6    // nao e diretorio
#define F12_EISDIR    -7    // e diretorio
#define F12_ENOTEMPTY -8    // diretorio nao vazio
#define F12_EFORMAT   -9    // nao e FAT12 / BPB invalido
#define F12_ENOMEM   -10
#define F12_EROFS    -11    // disquete protegido contra gravacao
#define F12_ENODISK  -12    // sem disquete / ilegivel
#define F12_EBUSY    -13    // diretorio corrente ou raiz

#define F12_ATTR_RO     0x01
#define F12_ATTR_HIDDEN 0x02
#define F12_ATTR_SYSTEM 0x04
#define F12_ATTR_VOLUME 0x08
#define F12_ATTR_DIR    0x10
#define F12_ATTR_ARCH   0x20

// Dispositivo de blocos (setores de 512 bytes). read/write devolvem 0 se deu certo.
typedef struct {
    int  (*read )(uint32_t lba, uint16_t count, uint8_t *buf);
    int  (*write)(uint32_t lba, uint16_t count, const uint8_t *buf);   // -3 = protegido
    int  (*probe)(void);                       // opcional: detecta o formato (0 = ha disco)
    int  (*geometry)(uint8_t spt, uint8_t heads, uint32_t total_sectors);   // opcional: geometria lida do BPB
    int  (*changed)(void);                     // opcional: 1 = disquete trocado
    void (*hold)(int on);                      // opcional: mantem o motor ligado
} Fat12Dev;

typedef struct {
    char     name[13];     // "NOME.EXT", "." ou ".."
    uint8_t  attr;
    uint32_t size;
    uint16_t date;         // formato FAT: (ano-1980)<<9 | mes<<5 | dia
    uint16_t time;         // hora<<11 | minuto<<5 | segundo/2
} F12Entry;

typedef struct {
    char     label[12];
    uint32_t total_kb;
    uint16_t spt, heads;
    uint32_t cluster_bytes;
    uint32_t total_clusters, free_clusters;
} F12Info;

// 'clock' (opcional) devolve a data/hora atual no formato FAT.
void f12_init(const Fat12Dev *dev, void (*clock)(uint16_t *date, uint16_t *time));

// Varias unidades: cada uma tem o seu contexto (FAT, pasta atual, montagem).
typedef struct F12Ctx F12Ctx;
F12Ctx *f12_ctx_new(void);               // contexto vazio (chame f12_init depois de f12_ctx_switch)
void    f12_ctx_switch(F12Ctx *to);      // as chamadas f12_* seguintes valem para esse contexto

// Formatacao rapida (boot sector + FATs + raiz vazias). total_kb: 360, 720, 1200, 1440 ou 2880.
// Remonta sozinha na proxima operacao. WRITE do disquete devolve F12_EROFS se protegido.
int  f12_format(uint32_t total_kb, const char *label);

int  f12_mount(void);          // le o BPB e a FAT (feito sozinho no primeiro uso e a cada troca)
void f12_unmount(void);
int  f12_mounted(void);
int  f12_info(F12Info *out);

// Caminhos: "A/B/ARQ.TXT", "/A/B", "..", separador '/' ou '\\'. Vazio/NULL = diretorio corrente.
int  f12_cd(const char *path);
void f12_pwd(char *buf, int n);
int  f12_list(const char *path, int (*cb)(const F12Entry *e, void *ud), void *ud);
int  f12_stat(const char *path, F12Entry *out);
int  f12_read_file(const char *path, uint8_t **data, uint32_t *size);   // kmalloc; liberar com kfree
int  f12_write_file(const char *path, const uint8_t *data, uint32_t size);
int  f12_delete(const char *path);
int  f12_mkdir(const char *path);
int  f12_rmdir(const char *path);
int  f12_rename(const char *from, const char *to);    // so dentro do mesmo diretorio

const char *f12_strerror(int code);

#endif
