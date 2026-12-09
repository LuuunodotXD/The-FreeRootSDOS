#ifndef FILECMD_H
#define FILECMD_H

#include <stdint.h>
#include "vfs.h"

// find, du, crc32, md5sum, sha256sum. Devolve 1 se a linha era um desses comandos (e ja rodou).
int file_shell_command(const char *cmd);

// Lista uma pasta num vetor alocado (kfree depois). Devolve a quantidade, ou <0 = erro do vfs.
int fs_list(const char *path, vfs_ent_t **out);

// Percorre a pasta e tudo dentro dela. cb recebe o caminho completo e a entrada; devolver
// diferente de zero para tudo. 0 = ok, <0 = erro do vfs.
typedef int (*fs_walk_fn)(const char *path, const vfs_ent_t *e, void *ud);
int fs_walk(const char *root, fs_walk_fn cb, void *ud);

// Casa "nome" contra um padrao com * e ? (sem diferenciar maiusculas)
int wild_match(const char *pat, const char *name);

#endif
