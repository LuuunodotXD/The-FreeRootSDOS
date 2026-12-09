#include <stdint.h>
#include "fs_disk.h"
#include "storage.h"
#include "kmalloc.h"
#include "terminal.h"

// ------------------------------------------------------------
// Acesso ao disco pela camada de armazenamento (storage), que usa o driver do
// drive de boot: ATA no HD, FDC no disquete. Antes chamava o ATA direto, e no
// boot por disquete cada leitura esperava ~8 s por um HD que nao existe.
// ------------------------------------------------------------
static int disk_read(uint32_t lba, uint8_t *buf)        { return storage_read(lba, 1, buf); }
static int disk_write(uint32_t lba, const uint8_t *buf) { return storage_write(lba, 1, buf); }

// ------------------------------------------------------------
// Funções auxiliares de memória
// (prefixo fsd_: com o nome memcpy/memset o GCC pode transformar o próprio laço
//  em uma chamada a memcpy => recursão infinita em -O2, e dá aviso de builtin)
// ------------------------------------------------------------
static void *fsd_memcpy(void *dest, const void *src, int n) {
    char *d = dest;
    const char *s = src;
    while (n--) *d++ = *s++;
    return dest;
}

static void *fsd_memset(void *s, int c, int n) {
    char *p = s;
    while (n--) *p++ = (char)c;
    return s;
}

// ------------------------------------------------------------
// Utilitários de string (essenciais)
// ------------------------------------------------------------
static int fsd_strlen(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static int strcmpi(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return *a - *b;
}

static void strcpy_lower(char *dst, const char *src, int max) {
    int i = 0;
    while (i < max-1 && src[i]) {
        char c = src[i];
        if (c >= 'A' && c <= 'Z') c += 32;
        dst[i++] = c;
    }
    dst[i] = '\0';
}

static void strcpy_upper(char *dst, const char *src, int max) {
    int i = 0;
    while (i < max-1 && src[i]) {
        char c = src[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        dst[i++] = c;
    }
    dst[i] = '\0';
}

static int valid_name(const char *s, int maxlen) {
    if (!s || !s[0] || fsd_strlen(s) > maxlen) return 0;
    // Permite "." e ".."? Não, são proibidos.
    if ((s[0] == '.' && s[1] == '\0') || (s[0] == '.' && s[1] == '.' && s[2] == '\0'))
        return 0;
    for (int i = 0; s[i]; i++) {
        char c = s[i];
        // Permite ponto apenas no primeiro caractere
        if (i == 0 && c == '.') continue;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

// ------------------------------------------------------------
// Estruturas globais
// ------------------------------------------------------------
static fsd_entry_t table[FSD_MAX];
static uint8_t cwd = FSD_ROOT;
static uint8_t sec_bitmap[(FSD_DATA_SECTORS + 7) / 8];
uint32_t fsd_base_lba = 617;   // valor padrão (caso bootloader antigo)

// ------------------------------------------------------------
// Cache de leitura
// fsd_read()/fsd_read_idx() devolvem um ponteiro para o conteúdo do arquivo em
// RAM. O buffer é do cache (bloco "pinned"): cada arquivo é lido do disco uma
// vez, chamadas seguintes devolvem o mesmo ponteiro, e kfree() nele é ignorado.
// Resultado: quem lê não precisa liberar (e não vaza se esquecer).
// O ponteiro vale até o arquivo ser regravado/apagado, o disco remontado,
// fsd_cache_flush() ou falta de memória (o mais antigo é descartado primeiro).
// ------------------------------------------------------------
static char    *rcache[FSD_MAX];
static uint32_t rstamp[FSD_MAX];
static uint32_t rclock;

static void cache_drop(int i) {
    if (i >= 0 && i < FSD_MAX && rcache[i]) { kfree_owned(rcache[i]); rcache[i] = 0; }
}

void fsd_cache_flush(void) {
    for (int i = 0; i < FSD_MAX; i++) cache_drop(i);
}

static int cache_evict_oldest(void) {
    int best = -1;
    for (int i = 0; i < FSD_MAX; i++)
        if (rcache[i] && (best < 0 || rstamp[i] < rstamp[best])) best = i;
    if (best < 0) return 0;
    cache_drop(best);
    return 1;
}

// ------------------------------------------------------------
// Busca na tabela
// ------------------------------------------------------------
// Busca por nome (+ext, se arquivo) no diretório 'parent', SOMENTE do tipo pedido.
// (antes ignorava o tipo: gravar "docs.txt" com um diretório DOCS existente
//  reaproveitava a entrada do diretório e corrompia tabela e bitmap)
static int find_entry(const char *name, const char *ext, uint8_t parent, uint8_t type) {
    for (int i = 1; i < FSD_MAX; i++) {          // 0 = raiz
        if (table[i].type != type) continue;
        if (table[i].parent != parent) continue;
        if (strcmpi(table[i].name, name) != 0) continue;
        if (type == FSD_FILE &&
            strcmpi(table[i].ext, ext ? ext : "") != 0) continue;
        return i;
    }
    return -1;
}

static int free_slot(void) {
    for (int i = 1; i < FSD_MAX; i++)
        if (table[i].type == FSD_FREE) return i;
    return -1;
}

// ------------------------------------------------------------
// Bitmap de setores
// ------------------------------------------------------------
// uint32_t (e não int): divisão/módulo com sinal por 8 gera CMOV, que não existe em 486 e
// derrubava o boot (#UD) no fsck, que chama sec_set() ao montar um disco com arquivos.
static int sec_used(uint32_t s) {
    return (sec_bitmap[s >> 3] >> (s & 7)) & 1;
}

static void sec_set(uint32_t s, int used) {
    if (used) sec_bitmap[s >> 3] |=  (uint8_t)(1u << (s & 7));
    else      sec_bitmap[s >> 3] &= (uint8_t)~(1u << (s & 7));
}

static int sec_alloc(int n) {
    int start = 0, count = 0;
    for (int i = 0; i < FSD_DATA_SECTORS; i++) {
        if (!sec_used(i)) {
            if (count == 0) start = i;
            if (++count == n) {
                for (int j = start; j < start + n; j++) sec_set(j, 1);
                return start;
            }
        } else count = 0;
    }
    return -1;
}

static void sec_free(int start, int n) {
    for (int i = start; i < start + n; i++) sec_set(i, 0);
}

// ------------------------------------------------------------
// Persistência
// ------------------------------------------------------------
static void save_super(void) {
    uint8_t buf[512] = {0};
    buf[0] = (FSD_MAGIC >> 0) & 0xFF;
    buf[1] = (FSD_MAGIC >> 8) & 0xFF;
    buf[2] = (FSD_MAGIC >> 16) & 0xFF;
    buf[3] = (FSD_MAGIC >> 24) & 0xFF;
    int bm_size = (FSD_DATA_SECTORS + 7) / 8;
    for (int i = 0; i < bm_size; i++) buf[4 + i] = sec_bitmap[i];
    disk_write(FSD_SECTOR_SB, buf);
}

static int load_super(void) {
    uint8_t buf[512];
    if (disk_read(FSD_SECTOR_SB, buf) != 0) return -1;
    uint32_t magic = buf[0] | (buf[1]<<8) | (buf[2]<<16) | ((uint32_t)buf[3]<<24);
    if (magic != FSD_MAGIC) return -1;
    int bm_size = (FSD_DATA_SECTORS + 7) / 8;
    for (int i = 0; i < bm_size; i++) sec_bitmap[i] = buf[4 + i];
    return 0;
}

static void save_table(void) {
    uint8_t buf[512];
    for (int s = 0; s < 4; s++) {
        fsd_memset(buf, 0, 512);
        for (int e = 0; e < 16; e++) {
            fsd_entry_t *en = &table[s*16 + e];
            uint8_t *p = buf + e*32;
            p[0] = en->type;
            p[1] = en->parent;
            fsd_memcpy(p+2, en->name, 9);
            fsd_memcpy(p+11, en->ext, 4);
            p[15] = (en->size >> 0) & 0xFF;
            p[16] = (en->size >> 8) & 0xFF;
            p[17] = (en->size >> 16) & 0xFF;
            p[18] = (en->size >> 24) & 0xFF;
            p[19] = en->start_sec & 0xFF;
            p[20] = (en->start_sec >> 8) & 0xFF;
            p[21] = en->num_secs & 0xFF;
            p[22] = (en->num_secs >> 8) & 0xFF;
        }
        disk_write(FSD_SECTOR_TABLE + s, buf);
    }
}

static int load_table(void) {
    uint8_t buf[512];
    int ok = 0;
    for (int s = 0; s < 4; s++) {
        if (disk_read(FSD_SECTOR_TABLE + s, buf) != 0) { ok = -1; continue; }
        for (int e = 0; e < 16; e++) {
            fsd_entry_t *en = &table[s*16 + e];
            uint8_t *p = buf + e*32;
            en->type = p[0];
            en->parent = p[1];
            fsd_memcpy(en->name, p+2, 9);
            fsd_memcpy(en->ext, p+11, 4);
            en->size = (uint32_t)p[15] | ((uint32_t)p[16]<<8) |
                       ((uint32_t)p[17]<<16) | ((uint32_t)p[18]<<24);
            en->start_sec = (uint16_t)p[19] | ((uint16_t)p[20]<<8);
            en->num_secs  = (uint16_t)p[21] | ((uint16_t)p[22]<<8);
        }
    }
    return ok;   // -1 se algum setor da tabela não pôde ser lido
}

// ------------------------------------------------------------
// fsck leve (roda ao montar)
// Corrige o que um disco antigo/corrompido pode trazer:
//  - entradas com tipo/pai inválido ou setores fora da área de dados
//  - entradas órfãs (pai removido pelo fsd_delete antigo, que não era recursivo)
//  - bitmap divergente da tabela (setores "vazados")
// O bitmap passa a ser sempre derivado da tabela. Retorna 1 se algo mudou.
// ------------------------------------------------------------
static int fsck(void) {
    int changed = 0;

    if (table[FSD_ROOT].type != FSD_DIR || table[FSD_ROOT].parent != FSD_ROOT) {
        table[FSD_ROOT].type   = FSD_DIR;
        table[FSD_ROOT].parent = FSD_ROOT;
        changed = 1;
    }
    table[FSD_ROOT].name[0] = '\0';

    // 1) entradas malformadas
    for (int i = 1; i < FSD_MAX; i++) {
        fsd_entry_t *e = &table[i];
        if (e->type == FSD_FREE) continue;
        e->name[8] = '\0';          // garante terminador (strcmpi não foge do array)
        e->ext[3]  = '\0';
        int bad = (e->type != FSD_FILE && e->type != FSD_DIR) || e->parent >= FSD_MAX;
        if (!bad && e->type == FSD_FILE && e->num_secs > 0 &&
            (uint32_t)e->start_sec + e->num_secs > FSD_DATA_SECTORS)
            bad = 1;
        if (bad) { e->type = FSD_FREE; changed = 1; }
    }

    // 2) órfãs e ciclos: subindo pelos pais (que precisam ser diretórios) tem que chegar à raiz
    uint8_t orphan[FSD_MAX];
    for (int i = 0; i < FSD_MAX; i++) {
        orphan[i] = 0;
        if (i == FSD_ROOT || table[i].type == FSD_FREE) continue;
        int cur = i, reached = 0;
        for (int step = 0; step <= FSD_MAX; step++) {
            if (cur == FSD_ROOT) { reached = 1; break; }
            int p = table[cur].parent;
            if (table[p].type != FSD_DIR) break;
            cur = p;
        }
        if (!reached) orphan[i] = 1;
    }
    for (int i = 1; i < FSD_MAX; i++)
        if (orphan[i]) { table[i].type = FSD_FREE; changed = 1; }

    // 3) bitmap reconstruído a partir dos arquivos que sobraram
    uint8_t old_bm[(FSD_DATA_SECTORS + 7) / 8];
    for (unsigned i = 0; i < sizeof(old_bm); i++) old_bm[i] = sec_bitmap[i];
    fsd_memset(sec_bitmap, 0, sizeof(sec_bitmap));
    for (int i = 1; i < FSD_MAX; i++) {
        if (table[i].type != FSD_FILE) continue;
        for (int s = 0; s < table[i].num_secs; s++)
            sec_set(table[i].start_sec + s, 1);
    }
    for (unsigned i = 0; i < sizeof(old_bm); i++)
        if (old_bm[i] != sec_bitmap[i]) { changed = 1; break; }

    return changed;
}

// ------------------------------------------------------------
// API pública
// ------------------------------------------------------------
void fsd_init(void) {
    fsd_cache_flush();
    for (int i = 0; i < FSD_MAX; i++) table[i].type = FSD_FREE;
    fsd_memset(sec_bitmap, 0, sizeof(sec_bitmap));
    if (load_super() == 0) {
        // só corrige/regrava se a tabela foi lida inteira (erro de leitura não pode virar "disco vazio")
        if (load_table() == 0 && fsck()) {
            save_super();
            save_table();
        }
    } else {
        table[FSD_ROOT].type = FSD_DIR;
        table[FSD_ROOT].parent = FSD_ROOT;
        table[FSD_ROOT].name[0] = '\0';
        save_super();
        save_table();
    }
    cwd = FSD_ROOT;
}

void fsd_init_at(uint32_t lba) {
    fsd_base_lba = lba;
    fsd_init();
}

uint8_t fsd_cwd(void) { return cwd; }
void    fsd_set_cwd(uint8_t idx) { cwd = idx; }
const char *fsd_cwd_name(void) { return table[cwd].name; }
fsd_entry_t *fsd_table(void) { return table; }
int fsd_max(void) { return FSD_MAX; }

// temporariamente:
void fsd_cwd_path(char *buf, int maxlen) {
    if (cwd == FSD_ROOT) { buf[0] = '\0'; return; }

    uint8_t stack[FSD_MAX];
    int depth = 0;
    uint8_t cur = cwd;

    while (depth < FSD_MAX) {
        stack[depth++] = cur;
        uint8_t par = table[cur].parent;
        if (par == cur || par == FSD_ROOT) break;
        cur = par;
    }

    int pos = 0;
    for (int i = depth - 1; i >= 0 && pos < maxlen - 2; i--) {
        buf[pos++] = '/';
        const char *n = table[stack[i]].name;
        for (int j = 0; n[j] && pos < maxlen - 2; j++)
            buf[pos++] = n[j];
    }
    buf[pos] = '\0';
}

void fsd_split(const char *input, char *name, char *ext) {
    const char *dot = 0;
    for (const char *p = input; *p; p++) if (*p == '.') dot = p;
    if (dot && dot != input) {
        int nlen = dot - input;
        if (nlen > FSD_NAME_LEN) nlen = FSD_NAME_LEN;
        char tmp[FSD_NAME_LEN+1];
        fsd_memcpy(tmp, input, nlen);
        tmp[nlen] = '\0';
        strcpy_lower(name, tmp, FSD_NAME_LEN+1);
        strcpy_lower(ext, dot+1, FSD_EXT_LEN+1);
    } else {
        strcpy_lower(name, input, FSD_NAME_LEN+1);
        ext[0] = '\0';
    }
}

int fsd_cd(const char *name) {
    if (strcmpi(name, "..") == 0) {
        cwd = table[cwd].parent;
        return 0;
    }
    int idx = find_entry(name, "", cwd, FSD_DIR);
    if (idx < 0) return -1;
    cwd = (uint8_t)idx;
    return 0;
}

int fsd_mkdir(const char *name) {
    if (!valid_name(name, FSD_NAME_LEN)) return -2;
    if (find_entry(name, "", cwd, FSD_DIR)  >= 0) return -3;
    if (find_entry(name, "", cwd, FSD_FILE) >= 0) return -3;   // arquivo sem extensão com o mesmo nome
    int idx = free_slot();
    if (idx < 0) return -1;
    table[idx].type = FSD_DIR;
    table[idx].parent = cwd;
    table[idx].size = 0;
    table[idx].start_sec = 0;
    table[idx].num_secs = 0;
    table[idx].ext[0] = '\0';
    strcpy_upper(table[idx].name, name, FSD_NAME_LEN+1);
    save_table();
    return idx;
}

int fsd_write_in(uint8_t dir, const char *name, const char *ext,
                 const char *content, uint32_t size) {
    if (!valid_name(name, FSD_NAME_LEN)) return -2;
    if (ext && ext[0] && !valid_name(ext, FSD_EXT_LEN)) return -2;
    if (dir >= FSD_MAX || table[dir].type != FSD_DIR) return -1;   // diretório inexistente

    int      idx    = find_entry(name, ext, dir, FSD_FILE);
    int      is_new = 0;
    uint16_t old_start = 0, old_num = 0;
    uint32_t old_size  = 0;
    int      alloc_start = 0, alloc_n = 0;     // setores novos já reservados (p/ rollback)

    if (idx >= 0) {
        cache_drop(idx);                      // conteúdo vai mudar
        old_start = table[idx].start_sec;
        old_num   = table[idx].num_secs;
        old_size  = table[idx].size;
        if (old_num > 0) sec_free(old_start, old_num);
        table[idx].size = 0;
        table[idx].num_secs = 0;
        table[idx].start_sec = 0;
    } else {
        idx = free_slot();
        if (idx < 0) return -1;
        is_new = 1;
        table[idx].type = FSD_FILE;
        table[idx].parent = dir;
        table[idx].size = 0;
        table[idx].num_secs = 0;
        table[idx].start_sec = 0;
        strcpy_lower(table[idx].name, name, FSD_NAME_LEN+1);
        strcpy_lower(table[idx].ext, ext ? ext : "", FSD_EXT_LEN+1);
    }

    if (content && size > 0) {
        int nsecs = (int)((size + 511) / 512);
        int start = sec_alloc(nsecs);
        if (start < 0) goto fail;              // sem espaço: mantém o arquivo antigo intacto
        alloc_start = start;
        alloc_n = nsecs;

        uint8_t buf[512];
        uint32_t written = 0;
        for (int s = 0; s < nsecs; s++) {
            fsd_memset(buf, 0, 512);
            for (int i = 0; i < 512 && written < size; i++)
                buf[i] = content[written++];
            if (disk_write(FSD_SECTOR_DATA + start + s, buf) != 0) goto fail;
        }
        table[idx].size = size;
        table[idx].start_sec = (uint16_t)start;
        table[idx].num_secs = (uint16_t)nsecs;
    }

    save_super();
    save_table();
    return 0;

fail:
    // desfaz: libera o que reservou e restaura a entrada anterior
    // (a tabela em disco ainda não foi alterada, então fica consistente)
    if (alloc_n > 0) sec_free(alloc_start, alloc_n);
    if (is_new) {
        table[idx].type = FSD_FREE;
    } else {
        table[idx].size = old_size;
        table[idx].start_sec = old_start;
        table[idx].num_secs = old_num;
        for (int s = 0; s < old_num; s++) sec_set(old_start + s, 1);
    }
    return -1;
}

// ------------------------------------------------------------
// Gravacao em partes (usada pelo wget): sem precisar ter o arquivo inteiro na RAM.
//
// Como os arquivos aqui ocupam setores seguidos, nao da pra "crescer" um arquivo no
// meio do disco. Entao o begin() reserva a MAIOR faixa livre de setores, o append()
// vai escrevendo nela, e o end() devolve a sobra do final. O arquivo antigo (se
// existir) so e apagado no end(), quando o novo ja esta inteiro no disco; se algo
// falhar no meio, o antigo continua intacto e nada fica pela metade.
// ------------------------------------------------------------
static struct {
    int      active;
    int      failed;
    int      idx;         // entrada da tabela que vai receber o arquivo
    int      is_new;
    uint8_t  dir;
    char     name[9], ext[4];
    int      start;       // primeiro setor reservado (relativo a FSD_SECTOR_DATA)
    int      reserved;    // quantos setores reservados
    int      next;        // proximo setor a escrever (0..reserved)
    uint32_t size;        // bytes recebidos ate agora
    uint8_t  buf[512];
    int      fill;        // bytes pendentes em buf
} st;

// Acha a maior sequencia de setores livres. Devolve o tamanho (0 se o disco esta cheio).
static int sec_largest_run(int *start_out) {
    int best_start = 0, best_len = 0, cur_start = 0, cur_len = 0;
    for (int i = 0; i < FSD_DATA_SECTORS; i++) {
        if (!sec_used(i)) {
            if (cur_len == 0) cur_start = i;
            cur_len++;
            if (cur_len > best_len) { best_len = cur_len; best_start = cur_start; }
        } else cur_len = 0;
    }
    *start_out = best_start;
    return best_len;
}

int fsd_stream_begin(const char *name, const char *ext) {
    if (st.active) return -1;                                  // ja tem um arquivo sendo gravado
    if (!valid_name(name, FSD_NAME_LEN)) return -2;
    if (ext && ext[0] && !valid_name(ext, FSD_EXT_LEN)) return -2;

    int idx = find_entry(name, ext, cwd, FSD_FILE);
    int is_new = 0;
    if (idx < 0) {
        idx = free_slot();
        if (idx < 0) return -1;                                // tabela cheia
        is_new = 1;
    }

    int start, len = sec_largest_run(&start);
    if (len == 0) return -3;                                   // disco cheio
    for (int i = 0; i < len; i++) sec_set(start + i, 1);       // reserva tudo (ainda nao salvo no disco)

    st.active = 1; st.failed = 0; st.idx = idx; st.is_new = is_new; st.dir = cwd;
    strcpy_lower(st.name, name, FSD_NAME_LEN + 1);
    strcpy_lower(st.ext, ext ? ext : "", FSD_EXT_LEN + 1);
    st.start = start; st.reserved = len; st.next = 0; st.size = 0; st.fill = 0;
    return 0;
}

static int stream_flush_sector(void) {
    if (st.next >= st.reserved) return -1;                     // acabou o espaco livre
    while (st.fill < 512) st.buf[st.fill++] = 0;               // completa com zeros
    if (disk_write(FSD_SECTOR_DATA + st.start + st.next, st.buf) != 0) return -1;
    st.next++;
    st.fill = 0;
    return 0;
}

int fsd_stream_append(const char *data, uint32_t len) {
    if (!st.active || st.failed) return -1;
    for (uint32_t i = 0; i < len; i++) {
        st.buf[st.fill++] = (uint8_t)data[i];
        st.size++;
        if (st.fill == 512 && stream_flush_sector() != 0) { st.failed = 1; return -2; }
    }
    return 0;
}

// Desfaz tudo: libera a reserva e deixa o arquivo antigo como estava.
void fsd_stream_abort(void) {
    if (!st.active) return;
    sec_free(st.start, st.reserved);
    if (!st.is_new && table[st.idx].num_secs > 0)              // o antigo continua valendo
        for (int s = 0; s < table[st.idx].num_secs; s++) sec_set(table[st.idx].start_sec + s, 1);
    st.active = 0;
}

int fsd_stream_end(void) {
    if (!st.active) return -1;
    if (!st.failed && st.fill > 0 && stream_flush_sector() != 0) st.failed = 1;
    if (st.failed) { fsd_stream_abort(); return -2; }

    int nsecs = (int)((st.size + 511) / 512);
    if (nsecs < st.reserved) sec_free(st.start + nsecs, st.reserved - nsecs);   // devolve a sobra

    int idx = st.idx;
    if (!st.is_new) {                                          // troca o conteudo antigo pelo novo
        cache_drop(idx);
        if (table[idx].num_secs > 0) sec_free(table[idx].start_sec, table[idx].num_secs);
    } else {
        table[idx].type = FSD_FILE;
        table[idx].parent = st.dir;
        strcpy_lower(table[idx].name, st.name, FSD_NAME_LEN + 1);
        strcpy_lower(table[idx].ext, st.ext, FSD_EXT_LEN + 1);
    }
    table[idx].size = st.size;
    table[idx].start_sec = (uint16_t)(nsecs ? st.start : 0);
    table[idx].num_secs = (uint16_t)nsecs;
    if (nsecs == 0) sec_free(st.start, 0);

    st.active = 0;
    save_super();
    save_table();
    return 0;
}

int fsd_write(const char *name, const char *ext,
              const char *content, uint32_t size) {
    return fsd_write_in(cwd, name, ext, content, size);
}

static const char *read_cached(int idx) {
    if (idx < 1 || idx >= FSD_MAX) return 0;
    if (table[idx].type != FSD_FILE || table[idx].size == 0) return 0;
    if (rcache[idx]) { rstamp[idx] = ++rclock; return rcache[idx]; }

    uint32_t size = table[idx].size;
    char *buf = (char*)kmalloc_pinned(size + 1);
    while (!buf && cache_evict_oldest())          // sem memória: descarta o mais antigo e tenta de novo
        buf = (char*)kmalloc_pinned(size + 1);
    if (!buf) return 0;

    uint8_t sector[512];
    uint32_t pos = 0;
    for (int s = 0; s < table[idx].num_secs; s++) {
        if (disk_read(FSD_SECTOR_DATA + table[idx].start_sec + s, sector) != 0) {
            kfree_owned(buf);
            return 0;
        }
        for (int i = 0; i < 512 && pos < size; i++)
            buf[pos++] = sector[i];
    }
    buf[pos] = '\0';
    rcache[idx] = buf;
    rstamp[idx] = ++rclock;
    return buf;
}

// Não precisa liberar o resultado (kfree() nele é ignorado).
const char *fsd_read(const char *name, const char *ext) {
    return read_cached(find_entry(name, ext, cwd, FSD_FILE));
}

const char *fsd_read_idx(int idx) {
    return read_cached(idx);
}

// Opcional: o buffer pertence ao cache. Mantida por compatibilidade.
void fsd_kfree_read(const char *p) { (void)p; }

// Libera uma entrada (e os setores, se for arquivo)
static void free_entry(int i) {
    cache_drop(i);
    if (table[i].type == FSD_FILE && table[i].num_secs > 0)
        sec_free(table[i].start_sec, table[i].num_secs);
    table[i].type = FSD_FREE;
    table[i].size = 0;
    table[i].num_secs = 0;
    table[i].start_sec = 0;
}

// Remove tudo que está dentro de 'dir', em qualquer profundidade
// (antes só os filhos diretos: netos ficavam órfãos e vazavam setores)
static void delete_tree(uint8_t dir) {
    for (int i = 1; i < FSD_MAX; i++) {
        if (table[i].type == FSD_FREE || table[i].parent != dir || i == dir) continue;
        if (table[i].type == FSD_DIR) delete_tree((uint8_t)i);
        free_entry(i);
    }
}

int fsd_delete(const char *name, const char *ext, int is_dir) {
    if (is_dir) {
        int idx = find_entry(name, "", cwd, FSD_DIR);
        if (idx < 0) return -1;
        uint8_t parent = table[idx].parent;
        delete_tree((uint8_t)idx);
        free_entry(idx);
        if (table[cwd].type == FSD_FREE) cwd = parent;   // cwd estava dentro da árvore removida
    } else {
        int idx = find_entry(name, ext, cwd, FSD_FILE);
        if (idx < 0) return -1;
        free_entry(idx);
    }
    save_super();
    save_table();
    return 0;
}

int fsd_rename(const char *name, const char *ext,
               const char *newname, const char *newext) {
    if (!valid_name(newname, FSD_NAME_LEN)) return -1;
    if (newext && newext[0] && !valid_name(newext, FSD_EXT_LEN)) return -1;
    int src = find_entry(name, ext, cwd, FSD_FILE);
    if (src < 0) return -1;
    if (find_entry(newname, newext, cwd, FSD_FILE) >= 0) return -2;
    strcpy_lower(table[src].name, newname, FSD_NAME_LEN+1);
    strcpy_lower(table[src].ext, newext ? newext : "", FSD_EXT_LEN+1);
    save_table();
    return 0;
}

void fsd_format(void) {
    fsd_cache_flush();
    for (int i = 1; i < FSD_MAX; i++) {
        if (table[i].type != FSD_FREE && table[i].num_secs > 0)
            sec_free(table[i].start_sec, table[i].num_secs);
        table[i].type = FSD_FREE;
    }
    fsd_memset(sec_bitmap, 0, sizeof(sec_bitmap));
    cwd = FSD_ROOT;
    save_super();
    save_table();
}
