// runsilent.c — Executa .bin/.cha sem abrir janela de terminal.
//
// Usa o mesmo VFS do shell (qualquer unidade, caminho completo tipo "A:/jogos/foo.bin") e o
// mesmo interpretador de comandos (parse_and_execute) para scripts .cha — nao duplica
// logica de parsing de comandos.

#include "runsilent.h"
#include "vfs.h"
#include "shell.h"
#include "kmalloc.h"
#include <stdint.h>

// ----------------------------------------------------------------
// .bin — copia pra 0x20000 e chama. Bloqueia até `ret`.
// ----------------------------------------------------------------
int run_bin_silent(const char *path) {
    const uint8_t *data; uint32_t size; void *rel;
    if (vfs_load(path, &data, &size, &rel) < 0) return 0;
    if (size == 0 || size > 0x60000) { vfs_release(rel); return 0; }   // 0x20000 + 384 KB ainda fica abaixo do video

    uint8_t *dest = (uint8_t *)0x20000;
    for (uint32_t i = 0; i < size; i++) dest[i] = data[i];
    vfs_release(rel);

    asm volatile ("mov $0x20000, %%eax\n\t" "call *%%eax" : :
                  : "eax", "ecx", "edx", "ebx", "esi", "edi", "cc", "memory");
    return 1;
}

// ----------------------------------------------------------------
// .cha — le como texto e roda cada linha via parse_and_execute()
// ----------------------------------------------------------------
int run_cha_silent(const char *path) {
    const uint8_t *data; uint32_t size; void *rel;
    if (vfs_load(path, &data, &size, &rel) < 0) return 0;

    // copia: os comandos do script podem mexer na unidade de onde ele veio
    char *src = (char *)kmalloc(size + 1);
    if (!src) { vfs_release(rel); return 0; }
    for (uint32_t i = 0; i < size; i++) src[i] = (char)data[i];
    src[size] = 0;
    vfs_release(rel);

    char line[512];
    const char *p = src;
    while (*p) {
        int i = 0;
        while (*p && *p != '\n' && i < (int)sizeof(line) - 1) line[i++] = *p++;
        line[i] = 0;
        if (*p == '\n') p++;
        if (line[0]) parse_and_execute(line);
    }
    kfree(src);
    return 1;
}

// ----------------------------------------------------------------
// Despacho por extensão do ULTIMO pedaco do caminho (sem extensao = .bin)
// ----------------------------------------------------------------
int run_program_silent(const char *path) {
    int dot = -1, n = 0;
    for (; path[n]; n++) {
        if (path[n] == '.') dot = n;
        if (path[n] == '/' || path[n] == ':') dot = -1;
    }
    if (dot < 0) {
        char p2[128];
        if (vfs_default_ext(path, "bin", p2, sizeof p2) < 0) return 0;
        return run_bin_silent(p2);
    }
    char e = path[dot + 1];
    if (e == 'b' || e == 'B') return run_bin_silent(path);
    if (e == 'c' || e == 'C') return run_cha_silent(path);
    return 0;
}
