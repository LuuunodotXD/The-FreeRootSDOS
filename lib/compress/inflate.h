// inflate.h - descompressao deflate / gzip (RFC 1951 / 1952), feita para o 80386.
//
// Dois modos:
//   *_buf    a saida inteira cabe na memoria: decodifica direto no buffer, sem janela nem copias.
//   *_stream a saida vai saindo por um callback (sink); usa uma janela de 32 KB + 32 KB de trabalho
//            (64 KB de heap), entao serve para arquivos maiores que a memoria livre.
//
// Retorno: 0 = ok, negativo = erro (INF_E*).
#ifndef INFLATE_H
#define INFLATE_H
#include <stdint.h>

#define INF_OK        0
#define INF_EDATA    -1     // dados invalidos (codigo Huffman, distancia, bloco...)
#define INF_EINPUT   -2     // a entrada acabou antes do fim do fluxo
#define INF_EOUTPUT  -3     // o buffer de saida e pequeno demais
#define INF_ENOMEM   -4
#define INF_ESINK    -5     // o callback de saida recusou os dados
#define INF_EHEADER  -6     // cabecalho gzip invalido
#define INF_ECRC     -7     // CRC32 ou tamanho do trailer nao batem
const char *inflate_strerror(int code);

// Recebe um pedaco da saida; devolve 0 se aceitou (qualquer outro valor aborta com INF_ESINK).
typedef int (*inf_sink_fn)(const uint8_t *buf, uint32_t len, void *ud);

// ---- deflate cru ----
// 'used' (opcional) = bytes de entrada consumidos ate o fim do fluxo; 'outlen' (opcional) = bytes gerados.
int inflate_buf(const uint8_t *src, uint32_t srclen, uint8_t *dst, uint32_t dstcap,
                uint32_t *outlen, uint32_t *used);
int inflate_stream(const uint8_t *src, uint32_t srclen, inf_sink_fn sink, void *ud,
                   uint32_t *outlen, uint32_t *used);

// ---- gzip (varios membros concatenados tambem). Confere CRC32 e tamanho. ----
// gzip_peek(): le o cabecalho e o trailer sem descompactar. isize = tamanho original (mod 2^32) do
// ultimo membro; name recebe o nome gravado no cabecalho (FNAME) ou "" (name pode ser 0).
int gzip_peek(const uint8_t *src, uint32_t srclen, uint32_t *isize, char *name, int namemax);
int gunzip_buf(const uint8_t *src, uint32_t srclen, uint8_t *dst, uint32_t dstcap, uint32_t *outlen);
int gunzip_stream(const uint8_t *src, uint32_t srclen, inf_sink_fn sink, void *ud, uint32_t *outlen);

// CRC32 (o mesmo do gzip/zip/png). Comece com crc = 0.
uint32_t crc32_update(uint32_t crc, const uint8_t *p, uint32_t n);

#endif
