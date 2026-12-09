#ifndef CRYPTO_H
#define CRYPTO_H
#include <stdint.h>

// Primitivas criptográficas mínimas para o TLS 1.2 (sem libc, sem uint64 em
// divisões — não precisa de libgcc além do que o gcc já inline).

// ---- SHA-256 ----
typedef struct {
    uint32_t h[8];
    uint8_t  buf[64];
    uint32_t buflen;
    uint32_t total;      // total de bytes processados
} Sha256;

void sha256_init(Sha256 *c);
void sha256_update(Sha256 *c, const uint8_t *data, uint32_t len);
void sha256_final(Sha256 *c, uint8_t out[32]);

// HMAC-SHA256 sobre duas partes concatenadas (m2 pode ser NULL com l2 = 0)
void hmac_sha256(const uint8_t *key, uint32_t klen,
                 const uint8_t *m1, uint32_t l1,
                 const uint8_t *m2, uint32_t l2,
                 uint8_t out[32]);

// ---- AES-128-GCM ----
typedef struct {
    uint8_t rk[176];     // chaves de rodada
    uint8_t h[16];       // subchave do GHASH
    uint64_t hh[16];     // tabela de 4 bits do GHASH (metade alta)
    uint64_t hl[16];     // tabela de 4 bits do GHASH (metade baixa)
} AesGcm;

void aesgcm_init(AesGcm *g, const uint8_t key[16]);

// Cifra len bytes (in pode ser igual a out) e gera a tag de 16 bytes
void aesgcm_encrypt(const AesGcm *g, const uint8_t iv[12],
                    const uint8_t *aad, uint32_t aadlen,
                    const uint8_t *in, uint32_t len,
                    uint8_t *out, uint8_t tag[16]);

// Retorna 0 se a tag bate (e só então decifra), -1 se não bate
int  aesgcm_decrypt(const AesGcm *g, const uint8_t iv[12],
                    const uint8_t *aad, uint32_t aadlen,
                    const uint8_t *in, uint32_t len,
                    uint8_t *out, const uint8_t tag[16]);

// ---- X25519 ----
void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
void x25519_base(uint8_t out[32], const uint8_t scalar[32]);

// ---- Aleatório ----
// ATENÇÃO: a fonte de entropia é fraca (contador do PIT + timer). Alimente o pool com
// eventos imprevisíveis (teclado, mouse, jitter de rede) via crypto_random_add.
void crypto_random_add(uint32_t v);
void crypto_random(uint8_t *out, uint32_t n);

#endif
