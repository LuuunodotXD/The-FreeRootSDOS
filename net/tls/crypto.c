#include "crypto.h"

extern uint32_t timer_get_ticks(void);

// =====================================================================
//  SHA-256
// =====================================================================

static const uint32_t K256[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(Sha256 *c, const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[4*i] << 24) | ((uint32_t)p[4*i+1] << 16) |
               ((uint32_t)p[4*i+2] << 8) | p[4*i+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = ROR(w[i-2], 17) ^ ROR(w[i-2], 19)  ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22);
        uint32_t mj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g;  c->h[7] += h;
}

void sha256_init(Sha256 *c) {
    c->h[0] = 0x6a09e667; c->h[1] = 0xbb67ae85; c->h[2] = 0x3c6ef372; c->h[3] = 0xa54ff53a;
    c->h[4] = 0x510e527f; c->h[5] = 0x9b05688c; c->h[6] = 0x1f83d9ab; c->h[7] = 0x5be0cd19;
    c->buflen = 0;
    c->total  = 0;
}

void sha256_update(Sha256 *c, const uint8_t *data, uint32_t len) {
    c->total += len;
    while (len) {
        uint32_t n = 64 - c->buflen;
        if (n > len) n = len;
        for (uint32_t i = 0; i < n; i++) c->buf[c->buflen + i] = data[i];
        c->buflen += n; data += n; len -= n;
        if (c->buflen == 64) { sha256_block(c, c->buf); c->buflen = 0; }
    }
}

void sha256_final(Sha256 *c, uint8_t out[32]) {
    uint32_t bits_hi = c->total >> 29;
    uint32_t bits_lo = c->total << 3;
    uint8_t pad = 0x80;
    sha256_update(c, &pad, 1);
    uint8_t zero = 0;
    while (c->buflen != 56) sha256_update(c, &zero, 1);
    uint8_t lenb[8] = {
        (uint8_t)(bits_hi >> 24), (uint8_t)(bits_hi >> 16), (uint8_t)(bits_hi >> 8), (uint8_t)bits_hi,
        (uint8_t)(bits_lo >> 24), (uint8_t)(bits_lo >> 16), (uint8_t)(bits_lo >> 8), (uint8_t)bits_lo
    };
    sha256_update(c, lenb, 8);
    for (int i = 0; i < 8; i++) {
        out[4*i]   = (uint8_t)(c->h[i] >> 24);
        out[4*i+1] = (uint8_t)(c->h[i] >> 16);
        out[4*i+2] = (uint8_t)(c->h[i] >> 8);
        out[4*i+3] = (uint8_t)(c->h[i]);
    }
}

void hmac_sha256(const uint8_t *key, uint32_t klen,
                 const uint8_t *m1, uint32_t l1,
                 const uint8_t *m2, uint32_t l2,
                 uint8_t out[32]) {
    uint8_t k0[64];
    for (int i = 0; i < 64; i++) k0[i] = 0;
    if (klen > 64) {
        Sha256 t; sha256_init(&t); sha256_update(&t, key, klen);
        sha256_final(&t, k0);
    } else {
        for (uint32_t i = 0; i < klen; i++) k0[i] = key[i];
    }
    uint8_t pad[64], inner[32];
    Sha256 c;

    for (int i = 0; i < 64; i++) pad[i] = k0[i] ^ 0x36;
    sha256_init(&c);
    sha256_update(&c, pad, 64);
    if (l1) sha256_update(&c, m1, l1);
    if (l2) sha256_update(&c, m2, l2);
    sha256_final(&c, inner);

    for (int i = 0; i < 64; i++) pad[i] = k0[i] ^ 0x5c;
    sha256_init(&c);
    sha256_update(&c, pad, 64);
    sha256_update(&c, inner, 32);
    sha256_final(&c, out);
}

// =====================================================================
//  AES-128 (só o sentido de cifrar — o GCM não precisa do inverso)
// =====================================================================

static uint8_t sbox[256];
static int     sbox_ready = 0;

static uint8_t rotl8(uint8_t x, int s) { return (uint8_t)((x << s) | (x >> (8 - s))); }

// Gera a S-box em vez de guardar a tabela inteira (menos chance de typo)
static void sbox_build(void) {
    uint8_t p = 1, q = 1;
    do {
        p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));
        q ^= (uint8_t)(q << 1);
        q ^= (uint8_t)(q << 2);
        q ^= (uint8_t)(q << 4);
        if (q & 0x80) q ^= 0x09;
        uint8_t x = (uint8_t)(q ^ rotl8(q, 1) ^ rotl8(q, 2) ^ rotl8(q, 3) ^ rotl8(q, 4));
        sbox[p] = (uint8_t)(x ^ 0x63);
    } while (p != 1);
    sbox[0] = 0x63;
    sbox_ready = 1;
}

static uint8_t xt(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }

static void aes_key_expand(const uint8_t key[16], uint8_t rk[176]) {
    for (int i = 0; i < 16; i++) rk[i] = key[i];
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = { rk[i-4], rk[i-3], rk[i-2], rk[i-1] };
        if ((i & 15) == 0) {
            uint8_t first = t[0];
            t[0] = (uint8_t)(sbox[t[1]] ^ rcon);
            t[1] = sbox[t[2]];
            t[2] = sbox[t[3]];
            t[3] = sbox[first];
            rcon = xt(rcon);
        }
        for (int j = 0; j < 4; j++) rk[i + j] = (uint8_t)(rk[i - 16 + j] ^ t[j]);
    }
}

static void aes_encrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16], t[16];
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ rk[i]);

    for (int round = 1; round <= 10; round++) {
        // SubBytes + ShiftRows (estado em ordem de colunas: s[4*c + r])
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++)
                t[4*c + r] = sbox[s[4 * ((c + r) & 3) + r]];

        if (round < 10) {
            // MixColumns
            for (int c = 0; c < 4; c++) {
                uint8_t a0 = t[4*c], a1 = t[4*c+1], a2 = t[4*c+2], a3 = t[4*c+3];
                uint8_t all = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
                s[4*c]   = (uint8_t)(a0 ^ all ^ xt((uint8_t)(a0 ^ a1)));
                s[4*c+1] = (uint8_t)(a1 ^ all ^ xt((uint8_t)(a1 ^ a2)));
                s[4*c+2] = (uint8_t)(a2 ^ all ^ xt((uint8_t)(a2 ^ a3)));
                s[4*c+3] = (uint8_t)(a3 ^ all ^ xt((uint8_t)(a3 ^ a0)));
            }
        } else {
            for (int i = 0; i < 16; i++) s[i] = t[i];
        }
        for (int i = 0; i < 16; i++) s[i] ^= rk[16 * round + i];
    }
    for (int i = 0; i < 16; i++) out[i] = s[i];
}

// =====================================================================
//  GCM
// =====================================================================

// Multiplicação no GHASH com tabela de 4 bits (método de Shoup): a tabela é
// calculada uma vez por chave e cada bloco de 16 bytes vira 32 consultas em vez
// de 128 iterações bit a bit.
static const uint64_t last4[16] = {
    0x0000, 0x1c20, 0x3840, 0x2460, 0x7080, 0x6ca0, 0x48c0, 0x54e0,
    0xe100, 0xfd20, 0xd940, 0xc560, 0x9180, 0x8da0, 0xa9c0, 0xb5e0
};

static void ghash_table_build(AesGcm *g) {
    uint64_t vh = 0, vl = 0;
    for (int i = 0; i < 8; i++)  vh = (vh << 8) | g->h[i];
    for (int i = 8; i < 16; i++) vl = (vl << 8) | g->h[i];

    g->hh[0] = 0; g->hl[0] = 0;
    g->hh[8] = vh; g->hl[8] = vl;
    for (int i = 4; i > 0; i >>= 1) {
        uint32_t t = (uint32_t)(vl & 1) * 0xe1000000u;
        vl = (vh << 63) | (vl >> 1);
        vh = (vh >> 1) ^ ((uint64_t)t << 32);
        g->hh[i] = vh; g->hl[i] = vl;
    }
    for (int i = 2; i < 16; i <<= 1) {
        uint64_t bh = g->hh[i], bl = g->hl[i];
        for (int j = 1; j < i; j++) {
            g->hh[i + j] = bh ^ g->hh[j];
            g->hl[i + j] = bl ^ g->hl[j];
        }
    }
}

// y = y * H
static void gcm_mul(uint8_t y[16], const AesGcm *g) {
    uint8_t lo = y[15] & 0xf, hi;
    uint64_t zh = g->hh[lo], zl = g->hl[lo];
    uint64_t rem;

    for (int i = 15; i >= 0; i--) {
        lo = y[i] & 0xf;
        hi = (uint8_t)(y[i] >> 4);
        if (i != 15) {
            rem = zl & 0xf;
            zl = (zh << 60) | (zl >> 4);
            zh = zh >> 4;
            zh ^= last4[rem] << 48;
            zh ^= g->hh[lo];
            zl ^= g->hl[lo];
        }
        rem = zl & 0xf;
        zl = (zh << 60) | (zl >> 4);
        zh = zh >> 4;
        zh ^= last4[rem] << 48;
        zh ^= g->hh[hi];
        zl ^= g->hl[hi];
    }
    for (int i = 0; i < 8; i++) {
        y[i]     = (uint8_t)(zh >> (56 - 8 * i));
        y[8 + i] = (uint8_t)(zl >> (56 - 8 * i));
    }
}

static void ghash_update(uint8_t y[16], const AesGcm *g, const uint8_t *d, uint32_t n) {
    while (n) {
        uint32_t k = n > 16 ? 16 : n;
        for (uint32_t i = 0; i < k; i++) y[i] ^= d[i];
        gcm_mul(y, g);
        d += k; n -= k;
    }
}

void aesgcm_init(AesGcm *g, const uint8_t key[16]) {
    if (!sbox_ready) sbox_build();
    aes_key_expand(key, g->rk);
    uint8_t zero[16] = {0};
    aes_encrypt_block(g->rk, zero, g->h);
    ghash_table_build(g);
}

static void gcm_make_j0(const uint8_t iv[12], uint8_t j0[16]) {
    for (int i = 0; i < 12; i++) j0[i] = iv[i];
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
}

static void gcm_ctr(const AesGcm *g, const uint8_t j0[16],
                    const uint8_t *in, uint32_t len, uint8_t *out) {
    uint8_t ctr[16], ks[16];
    for (int i = 0; i < 16; i++) ctr[i] = j0[i];
    uint32_t off = 0;
    while (off < len) {
        for (int i = 15; i >= 12; i--) if (++ctr[i]) break;   // inc32
        aes_encrypt_block(g->rk, ctr, ks);
        uint32_t n = len - off > 16 ? 16 : len - off;
        for (uint32_t i = 0; i < n; i++) out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
        off += n;
    }
}

static void gcm_tag(const AesGcm *g, const uint8_t j0[16],
                    const uint8_t *aad, uint32_t aadlen,
                    const uint8_t *ct, uint32_t len, uint8_t tag[16]) {
    uint8_t y[16] = {0};
    ghash_update(y, g, aad, aadlen);
    ghash_update(y, g, ct, len);

    uint32_t abits = aadlen << 3, cbits = len << 3;
    uint8_t lb[16] = {0};
    lb[4]  = (uint8_t)(abits >> 24); lb[5]  = (uint8_t)(abits >> 16);
    lb[6]  = (uint8_t)(abits >> 8);  lb[7]  = (uint8_t)abits;
    lb[12] = (uint8_t)(cbits >> 24); lb[13] = (uint8_t)(cbits >> 16);
    lb[14] = (uint8_t)(cbits >> 8);  lb[15] = (uint8_t)cbits;
    ghash_update(y, g, lb, 16);

    uint8_t s[16];
    aes_encrypt_block(g->rk, j0, s);
    for (int i = 0; i < 16; i++) tag[i] = (uint8_t)(s[i] ^ y[i]);
}

void aesgcm_encrypt(const AesGcm *g, const uint8_t iv[12],
                    const uint8_t *aad, uint32_t aadlen,
                    const uint8_t *in, uint32_t len,
                    uint8_t *out, uint8_t tag[16]) {
    uint8_t j0[16];
    gcm_make_j0(iv, j0);
    gcm_ctr(g, j0, in, len, out);
    gcm_tag(g, j0, aad, aadlen, out, len, tag);
}

int aesgcm_decrypt(const AesGcm *g, const uint8_t iv[12],
                   const uint8_t *aad, uint32_t aadlen,
                   const uint8_t *in, uint32_t len,
                   uint8_t *out, const uint8_t tag[16]) {
    uint8_t j0[16], calc[16];
    gcm_make_j0(iv, j0);
    gcm_tag(g, j0, aad, aadlen, in, len, calc);
    uint8_t diff = 0;
    for (int i = 0; i < 16; i++) diff |= (uint8_t)(calc[i] ^ tag[i]);
    if (diff) return -1;
    gcm_ctr(g, j0, in, len, out);
    return 0;
}

// =====================================================================
//  X25519 (adaptado do TweetNaCl — domínio público)
// =====================================================================

typedef int64_t gf[16];

static const gf gf_121665 = { 0xDB41, 1 };

static void car25519(gf o) {
    int64_t c;
    for (int i = 0; i < 16; i++) {
        o[i] += (1LL << 16);
        c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

static void sel25519(gf p, gf q, int b) {
    int64_t t, c = ~((int64_t)b - 1);
    for (int i = 0; i < 16; i++) {
        t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void pack25519(uint8_t *o, const gf n) {
    int b;
    gf m, t;
    for (int i = 0; i < 16; i++) t[i] = n[i];
    car25519(t); car25519(t); car25519(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i-1] >> 16) & 1);
            m[i-1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2*i]   = (uint8_t)(t[i] & 0xff);
        o[2*i+1] = (uint8_t)(t[i] >> 8);
    }
}

static void unpack25519(gf o, const uint8_t *n) {
    for (int i = 0; i < 16; i++) o[i] = n[2*i] + ((int64_t)n[2*i+1] << 8);
    o[15] &= 0x7fff;
}

static void fe_add(gf o, const gf a, const gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void fe_sub(gf o, const gf a, const gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] - b[i]; }

static void fe_mul(gf o, const gf a, const gf b) {
    int64_t t[31];
    for (int i = 0; i < 31; i++) t[i] = 0;
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++)
            t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; i++) o[i] = t[i];
    car25519(o);
    car25519(o);
}

static void fe_sq(gf o, const gf a) { fe_mul(o, a, a); }

static void fe_inv(gf o, const gf in) {
    gf c;
    for (int a = 0; a < 16; a++) c[a] = in[a];
    for (int a = 253; a >= 0; a--) {
        fe_sq(c, c);
        if (a != 2 && a != 4) fe_mul(c, c, in);
    }
    for (int a = 0; a < 16; a++) o[a] = c[a];
}

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]) {
    uint8_t z[32];
    int64_t x[80];
    int64_t r;
    gf a, b, c, d, e, f;

    for (int i = 0; i < 31; i++) z[i] = scalar[i];
    z[31] = (uint8_t)((scalar[31] & 127) | 64);
    z[0] &= 248;

    unpack25519(x, point);
    for (int i = 0; i < 16; i++) {
        b[i] = x[i];
        d[i] = a[i] = c[i] = 0;
    }
    a[0] = d[0] = 1;

    for (int i = 254; i >= 0; --i) {
        r = (z[i >> 3] >> (i & 7)) & 1;
        sel25519(a, b, (int)r);
        sel25519(c, d, (int)r);
        fe_add(e, a, c);
        fe_sub(a, a, c);
        fe_add(c, b, d);
        fe_sub(b, b, d);
        fe_sq(d, e);
        fe_sq(f, a);
        fe_mul(a, c, a);
        fe_mul(c, b, e);
        fe_add(e, a, c);
        fe_sub(a, a, c);
        fe_sq(b, a);
        fe_sub(c, d, f);
        fe_mul(a, c, gf_121665);
        fe_add(a, a, d);
        fe_mul(c, c, a);
        fe_mul(a, d, f);
        fe_mul(d, b, x);
        fe_sq(b, e);
        sel25519(a, b, (int)r);
        sel25519(c, d, (int)r);
    }
    for (int i = 0; i < 16; i++) {
        x[i + 16] = a[i];
        x[i + 32] = c[i];
        x[i + 48] = b[i];
        x[i + 64] = d[i];
    }
    fe_inv(x + 32, x + 32);
    fe_mul(x + 16, x + 16, x + 32);
    pack25519(out, x + 16);
}

void x25519_base(uint8_t out[32], const uint8_t scalar[32]) {
    uint8_t base[32] = { 9 };
    x25519(out, scalar, base);
}

// =====================================================================
//  Aleatório (pool + SHA-256)
// =====================================================================

static uint8_t  pool[32];
static uint32_t pool_ctr = 0;

// Lê o contador do PIT (canal 0). Todo PC tem, do 386 em diante, e ele muda a
// ~1,19 MHz, então duas leituras seguidas dão alguns bits de jitter. (Antes isto
// usava o rdtsc, que só existe do Pentium em diante e daria erro num 386/486.)
static uint32_t read_jitter(void) {
#ifdef CRYPTO_HOST_TEST            // só pros testes no PC, onde não dá pra mexer em porta de I/O
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return lo ^ hi;
#else
    uint8_t lo, hi;
    __asm__ volatile ("outb %%al, $0x43" : : "a"((uint8_t)0x00));   // trava o contador pra ler os 16 bits
    __asm__ volatile ("inb $0x40, %%al" : "=a"(lo));
    __asm__ volatile ("inb $0x40, %%al" : "=a"(hi));
    return ((uint32_t)hi << 8) | lo;
#endif
}

void crypto_random_add(uint32_t v) {
    Sha256 c;
    uint32_t j = read_jitter();
    uint8_t mix[8] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24),
                       (uint8_t)j, (uint8_t)(j >> 8), 0, 0 };
    sha256_init(&c);
    sha256_update(&c, pool, 32);
    sha256_update(&c, mix, 8);
    sha256_final(&c, pool);
}

void crypto_random(uint8_t *out, uint32_t n) {
    while (n) {
        uint32_t t = read_jitter(), k = timer_get_ticks(), ctr = ++pool_ctr;
        t |= read_jitter() << 16;
        uint8_t extra[12] = {
            (uint8_t)t, (uint8_t)(t >> 8), (uint8_t)(t >> 16), (uint8_t)(t >> 24),
            (uint8_t)k, (uint8_t)(k >> 8), (uint8_t)(k >> 16), (uint8_t)(k >> 24),
            (uint8_t)ctr, (uint8_t)(ctr >> 8), (uint8_t)(ctr >> 16), (uint8_t)(ctr >> 24)
        };
        Sha256 c; uint8_t blk[32];
        uint8_t tag0 = 0x00, tag1 = 0x01;
        // saída = H(pool | extra | 0)
        sha256_init(&c);
        sha256_update(&c, pool, 32);
        sha256_update(&c, extra, 12);
        sha256_update(&c, &tag0, 1);
        sha256_final(&c, blk);
        // novo pool = H(pool | extra | 1) — não dá pra derivar a partir da saída
        sha256_init(&c);
        sha256_update(&c, pool, 32);
        sha256_update(&c, extra, 12);
        sha256_update(&c, &tag1, 1);
        sha256_final(&c, pool);
        uint32_t m = n > 32 ? 32 : n;
        for (uint32_t i = 0; i < m; i++) out[i] = blk[i];
        out += m; n -= m;
    }
}
