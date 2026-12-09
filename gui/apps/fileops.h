#ifndef FILEOPS_H
#define FILEOPS_H
// fileops.h - operacoes de arquivo do explorador (copiar, mover, extrair), sem tela nenhuma.
// Tudo fala com o VFS, entao funciona entre A:, B:, C: e H:.

// Copia (move = 0) ou move (move = 1) um arquivo ou uma pasta inteira para dentro de dst_dir.
// Nunca sobrescreve: se o nome ja existe no destino, usa NOME~1.EXT, NOME~2.EXT...
// outpath (opcional) recebe o caminho final. Devolve 0 ou um codigo negativo do VFS.
int fo_transfer(const char *src, const char *dst_dir, int move, char *outpath, int outn);

// Cria uma pasta com nome livre dentro de parent ("C:/", "A:/docs"), tentando base, base~1...
// outpath recebe o caminho criado. Devolve 0 ou erro do VFS.
int fo_make_unique_dir(const char *parent, const char *base, char *outpath, int outn);

// Tipo do arquivo compactado pela extensao ("ZIP", "tgz"...): 0 = nao e, 1 = zip, 2 = tar/tgz, 3 = gz
int fo_archive_kind(const char *ext);

// Extrai o arquivo (zip, tar, tgz ou gz) para a pasta dest ("" = a mesma pasta do arquivo).
// msg recebe uma frase curta pro usuario (sucesso ou o motivo da falha). Devolve 0 se deu certo.
int fo_extract(const char *archive, const char *dest, char *msg, int msgn);

// Lista o que tem dentro de um zip/tar/tgz em out (texto, uma linha por arquivo). Devolve 0 ou -1.
int fo_list_archive(const char *archive, char *out, int outn);

// Nome (ultimo pedaco) de um caminho: "C:/a/b.txt" -> "b.txt"
const char *fo_basename(const char *path);

#endif
