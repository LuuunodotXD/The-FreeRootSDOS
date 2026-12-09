#ifndef P256_H
#define P256_H
#include <stdint.h>

// ECDH sobre a curva NIST P-256 (secp256r1), pensado pro TLS 1.2.
// Aritmética Montgomery com limbs de 32 bits, sem libc e sem divisão de 64 bits.
//
// Obs.: a multiplicação escalar NÃO é em tempo constante. Pra chaves efêmeras
// de TLS num SO de hobby isso é aceitável, mas não reaproveite o código onde
// um atacante possa medir o tempo de várias operações com a mesma chave.

// Gera um par de chaves. pub sai no formato não comprimido: 0x04 | X | Y (65 bytes).
// Retorna 0 se deu certo.
int p256_keygen(uint8_t priv[32], uint8_t pub[65]);

// Calcula o segredo compartilhado (coordenada X, 32 bytes big-endian).
// Retorna 0 se deu certo, -1 se o ponto do outro lado é inválido (não está na curva).
int p256_ecdh(uint8_t shared[32], const uint8_t priv[32], const uint8_t peer_pub[65]);

#endif
