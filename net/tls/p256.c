#include "p256.h"
#include "crypto.h"

// Números de 256 bits em 8 limbs de 32 bits, o menos significativo primeiro.
typedef uint32_t fe[8];

// p = 2^256 - 2^224 + 2^192 + 2^96 - 1
static const fe P = {
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0x00000000,
    0x00000000, 0x00000000, 0x00000001, 0xFFFFFFFF
};

// Ordem do grupo (n), em bytes big-endian — só usada pra validar a chave privada
static const uint8_t ORDER_N[32] = {
    0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xBC,0xE6,0xFA,0xAD,0xA7,0x17,0x9E,0x84,0xF3,0xB9,0xCA,0xC2,0xFC,0x63,0x25,0x51
};

static const uint8_t CURVE_B[32] = {
    0x5A,0xC6,0x35,0xD8,0xAA,0x3A,0x93,0xE7,0xB3,0xEB,0xBD,0x55,0x76,0x98,0x86,0xBC,
    0x65,0x1D,0x06,0xB0,0xCC,0x53,0xB0,0xF6,0x3B,0xCE,0x3C,0x3E,0x27,0xD2,0x60,0x4B
};
static const uint8_t GEN_X[32] = {
    0x6B,0x17,0xD1,0xF2,0xE1,0x2C,0x42,0x47,0xF8,0xBC,0xE6,0xE5,0x63,0xA4,0x40,0xF2,
    0x77,0x03,0x7D,0x81,0x2D,0xEB,0x33,0xA0,0xF4,0xA1,0x39,0x45,0xD8,0x98,0xC2,0x96
};
static const uint8_t GEN_Y[32] = {
    0x4F,0xE3,0x42,0xE2,0xFE,0x1A,0x7F,0x9B,0x8E,0xE7,0xEB,0x4A,0x7C,0x0F,0x9E,0x16,
    0x2B,0xCE,0x33,0x57,0x6B,0x31,0x5E,0xCE,0xCB,0xB6,0x40,0x68,0x37,0xBF,0x51,0xF5
};

static fe R2;            // 2^512 mod p (pra entrar no domínio Montgomery)
static fe ONE_M;         // 1 em Montgomery
static fe B_M;           // coeficiente b em Montgomery
static int ready = 0;

// ---------------------------------------------------------------------
//  Aritmética de campo (mod p)
// ---------------------------------------------------------------------

static void fe_copy(fe r, const fe a) { for (int i = 0; i < 8; i++) r[i] = a[i]; }

static int fe_is_zero(const fe a) {
    uint32_t x = 0;
    for (int i = 0; i < 8; i++) x |= a[i];
    return x == 0;
}

static int fe_eq(const fe a, const fe b) {
    uint32_t x = 0;
    for (int i = 0; i < 8; i++) x |= a[i] ^ b[i];
    return x == 0;
}

// a >= p ?
static int fe_ge_p(const fe a) {
    for (int i = 7; i >= 0; i--) {
        if (a[i] > P[i]) return 1;
        if (a[i] < P[i]) return 0;
    }
    return 1;
}

// r = a - p  (assume a >= p, ou carry de saída já foi considerado)
static void fe_sub_p(fe r, const fe a) {
    uint64_t borrow = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t d = (uint64_t)a[i] - P[i] - borrow;
        r[i] = (uint32_t)d;
        borrow = (d >> 32) & 1;
    }
}

static void fe_add(fe r, const fe a, const fe b) {
    uint64_t carry = 0;
    fe t;
    for (int i = 0; i < 8; i++) {
        uint64_t s = (uint64_t)a[i] + b[i] + carry;
        t[i] = (uint32_t)s;
        carry = s >> 32;
    }
    if (carry || fe_ge_p(t)) fe_sub_p(r, t);
    else fe_copy(r, t);
}

static void fe_sub(fe r, const fe a, const fe b) {
    uint64_t borrow = 0;
    fe t;
    for (int i = 0; i < 8; i++) {
        uint64_t d = (uint64_t)a[i] - b[i] - borrow;
        t[i] = (uint32_t)d;
        borrow = (d >> 32) & 1;
    }
    if (borrow) {   // deu negativo: soma p de volta
        uint64_t carry = 0;
        for (int i = 0; i < 8; i++) {
            uint64_t s = (uint64_t)t[i] + P[i] + carry;
            t[i] = (uint32_t)s;
            carry = s >> 32;
        }
    }
    fe_copy(r, t);
}

// Multiplicação de Montgomery (CIOS): r = a * b * 2^-256 mod p.
// Como p ≡ -1 (mod 2^32), o fator de redução (-p^-1 mod 2^32) vale 1,
// então "m" é simplesmente o limbo mais baixo do acumulador.
static void fe_mul(fe r, const fe a, const fe b) {
    uint32_t t[10];
    for (int i = 0; i < 10; i++) t[i] = 0;

    for (int i = 0; i < 8; i++) {
        uint64_t c = 0, x;
        for (int j = 0; j < 8; j++) {
            x = (uint64_t)t[j] + (uint64_t)a[j] * b[i] + c;
            t[j] = (uint32_t)x;
            c = x >> 32;
        }
        x = (uint64_t)t[8] + c;
        t[8] = (uint32_t)x;
        t[9] = (uint32_t)(x >> 32);

        uint32_t m = t[0];
        x = (uint64_t)t[0] + (uint64_t)m * P[0];
        c = x >> 32;
        for (int j = 1; j < 8; j++) {
            x = (uint64_t)t[j] + (uint64_t)m * P[j] + c;
            t[j - 1] = (uint32_t)x;
            c = x >> 32;
        }
        x = (uint64_t)t[8] + c;
        t[7] = (uint32_t)x;
        t[8] = t[9] + (uint32_t)(x >> 32);
        t[9] = 0;
    }

    fe out;
    for (int i = 0; i < 8; i++) out[i] = t[i];
    if (t[8] || fe_ge_p(out)) fe_sub_p(r, out);
    else fe_copy(r, out);
}

static void fe_sqr(fe r, const fe a) { fe_mul(r, a, a); }

static void fe_to_mont(fe r, const fe a)   { fe_mul(r, a, R2); }
static void fe_from_mont(fe r, const fe a) {
    fe one = {1, 0, 0, 0, 0, 0, 0, 0};
    fe_mul(r, a, one);
}

static void fe_from_bytes(fe r, const uint8_t b[32]) {
    for (int i = 0; i < 8; i++) {
        int o = 28 - 4 * i;
        r[i] = ((uint32_t)b[o] << 24) | ((uint32_t)b[o+1] << 16) | ((uint32_t)b[o+2] << 8) | b[o+3];
    }
}

static void fe_to_bytes(uint8_t b[32], const fe a) {
    for (int i = 0; i < 8; i++) {
        int o = 28 - 4 * i;
        b[o]   = (uint8_t)(a[i] >> 24); b[o+1] = (uint8_t)(a[i] >> 16);
        b[o+2] = (uint8_t)(a[i] >> 8);  b[o+3] = (uint8_t)a[i];
    }
}

// r = a^-1 (Fermat: a^(p-2)), tudo em Montgomery
static void fe_inv(fe r, const fe a) {
    fe exp, acc, base;
    fe_copy(exp, P);
    exp[0] -= 2;                       // p - 2  (P[0] = 0xFFFFFFFF, não dá empréstimo)
    fe_copy(acc, ONE_M);
    fe_copy(base, a);
    for (int i = 255; i >= 0; i--) {
        fe_sqr(acc, acc);
        if ((exp[i >> 5] >> (i & 31)) & 1) fe_mul(acc, acc, base);
    }
    fe_copy(r, acc);
}

static void init_constants(void) {
    if (ready) return;
    // R2 = 2^512 mod p, calculado dobrando 1 quinhentas e doze vezes
    fe x = {1, 0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 512; i++) fe_add(x, x, x);
    fe_copy(R2, x);

    fe one = {1, 0, 0, 0, 0, 0, 0, 0}, b;
    fe_to_mont(ONE_M, one);
    fe_from_bytes(b, CURVE_B);
    fe_to_mont(B_M, b);
    ready = 1;
}

// ---------------------------------------------------------------------
//  Pontos (coordenadas Jacobianas, tudo em Montgomery). Infinito: Z = 0.
// ---------------------------------------------------------------------

typedef struct { fe x, y, z; } Pt;

static void pt_set_inf(Pt *p) {
    fe_copy(p->x, ONE_M); fe_copy(p->y, ONE_M);
    for (int i = 0; i < 8; i++) p->z[i] = 0;
}

// Dobro (a = -3)
static void pt_dbl(Pt *r, const Pt *p) {
    if (fe_is_zero(p->z)) { pt_set_inf(r); return; }
    fe delta, gamma, beta, alpha, t1, t2, x3, y3, z3;

    fe_sqr(delta, p->z);
    fe_sqr(gamma, p->y);
    fe_mul(beta, p->x, gamma);

    fe_sub(t1, p->x, delta);
    fe_add(t2, p->x, delta);
    fe_mul(alpha, t1, t2);
    fe_add(t1, alpha, alpha);
    fe_add(alpha, t1, alpha);           // alpha = 3 * (x - delta) * (x + delta)

    fe_sqr(x3, alpha);
    fe_add(t1, beta, beta);
    fe_add(t1, t1, t1);
    fe_add(t2, t1, t1);                 // 8*beta
    fe_sub(x3, x3, t2);

    fe_add(z3, p->y, p->z);
    fe_sqr(z3, z3);
    fe_sub(z3, z3, gamma);
    fe_sub(z3, z3, delta);

    fe_sub(t1, t1, x3);                 // 4*beta - x3
    fe_mul(y3, alpha, t1);
    fe_sqr(t2, gamma);
    fe_add(t2, t2, t2);
    fe_add(t2, t2, t2);
    fe_add(t2, t2, t2);                 // 8*gamma^2
    fe_sub(y3, y3, t2);

    fe_copy(r->x, x3); fe_copy(r->y, y3); fe_copy(r->z, z3);
}

// Soma geral
static void pt_add(Pt *r, const Pt *p, const Pt *q) {
    if (fe_is_zero(p->z)) { *r = *q; return; }
    if (fe_is_zero(q->z)) { *r = *p; return; }

    fe z1z1, z2z2, u1, u2, s1, s2, h, i, j, rr, v, t, x3, y3, z3;

    fe_sqr(z1z1, p->z);
    fe_sqr(z2z2, q->z);
    fe_mul(u1, p->x, z2z2);
    fe_mul(u2, q->x, z1z1);
    fe_mul(t, q->z, z2z2);  fe_mul(s1, p->y, t);
    fe_mul(t, p->z, z1z1);  fe_mul(s2, q->y, t);

    fe_sub(h, u2, u1);
    fe_sub(rr, s2, s1);
    if (fe_is_zero(h)) {
        if (fe_is_zero(rr)) { pt_dbl(r, p); return; }   // mesmo ponto
        pt_set_inf(r);                                   // P + (-P)
        return;
    }
    fe_add(rr, rr, rr);                 // r = 2*(s2 - s1)

    fe_add(t, h, h);
    fe_sqr(i, t);                       // i = (2h)^2
    fe_mul(j, h, i);
    fe_mul(v, u1, i);

    fe_sqr(x3, rr);
    fe_sub(x3, x3, j);
    fe_sub(x3, x3, v);
    fe_sub(x3, x3, v);

    fe_sub(t, v, x3);
    fe_mul(y3, rr, t);
    fe_mul(t, s1, j);
    fe_add(t, t, t);
    fe_sub(y3, y3, t);

    fe_add(t, p->z, q->z);
    fe_sqr(t, t);
    fe_sub(t, t, z1z1);
    fe_sub(t, t, z2z2);
    fe_mul(z3, t, h);

    fe_copy(r->x, x3); fe_copy(r->y, y3); fe_copy(r->z, z3);
}

// r = k * p   (k em bytes big-endian, double-and-add da esquerda pra direita)
static void pt_mul(Pt *r, const uint8_t k[32], const Pt *p) {
    Pt acc;
    pt_set_inf(&acc);
    for (int i = 0; i < 256; i++) {
        pt_dbl(&acc, &acc);
        if ((k[i >> 3] >> (7 - (i & 7))) & 1) pt_add(&acc, &acc, p);
    }
    *r = acc;
}

// Converte pra afinas e devolve x,y em bytes. Retorna -1 se for o infinito.
static int pt_to_bytes(uint8_t x[32], uint8_t y[32], const Pt *p) {
    if (fe_is_zero(p->z)) return -1;
    fe zi, zi2, zi3, ax, ay;
    fe_inv(zi, p->z);
    fe_sqr(zi2, zi);
    fe_mul(zi3, zi2, zi);
    fe_mul(ax, p->x, zi2);
    fe_mul(ay, p->y, zi3);
    fe_from_mont(ax, ax);
    fe_from_mont(ay, ay);
    fe_to_bytes(x, ax);
    fe_to_bytes(y, ay);
    return 0;
}

// Compara big-endian: a < b ?
static int be_lt(const uint8_t *a, const uint8_t *b) {
    for (int i = 0; i < 32; i++) {
        if (a[i] < b[i]) return 1;
        if (a[i] > b[i]) return 0;
    }
    return 0;
}

// ---------------------------------------------------------------------
//  API
// ---------------------------------------------------------------------

int p256_keygen(uint8_t priv[32], uint8_t pub[65]) {
    init_constants();

    // Sorteia até cair em [1, n-1]
    for (int tries = 0; tries < 16; tries++) {
        crypto_random(priv, 32);
        uint8_t nz = 0;
        for (int i = 0; i < 32; i++) nz |= priv[i];
        if (nz && be_lt(priv, ORDER_N)) goto ok;
    }
    return -1;
ok:;
    fe gx, gy;
    Pt g, q;
    fe_from_bytes(gx, GEN_X); fe_to_mont(g.x, gx);
    fe_from_bytes(gy, GEN_Y); fe_to_mont(g.y, gy);
    fe_copy(g.z, ONE_M);

    pt_mul(&q, priv, &g);
    pub[0] = 0x04;
    if (pt_to_bytes(pub + 1, pub + 33, &q) < 0) return -1;
    return 0;
}

int p256_ecdh(uint8_t shared[32], const uint8_t priv[32], const uint8_t peer_pub[65]) {
    init_constants();
    if (peer_pub[0] != 0x04) return -1;

    fe px, py;
    fe_from_bytes(px, peer_pub + 1);
    fe_from_bytes(py, peer_pub + 33);
    if (fe_ge_p(px) || fe_ge_p(py)) return -1;

    Pt q, r;
    fe_to_mont(q.x, px);
    fe_to_mont(q.y, py);
    fe_copy(q.z, ONE_M);

    // Confere se o ponto está mesmo na curva: y^2 = x^3 - 3x + b
    fe lhs, rhs, t;
    fe_sqr(lhs, q.y);
    fe_sqr(t, q.x);
    fe_mul(rhs, t, q.x);
    fe_add(t, q.x, q.x);
    fe_add(t, t, q.x);                  // 3x
    fe_sub(rhs, rhs, t);
    fe_add(rhs, rhs, B_M);
    if (!fe_eq(lhs, rhs)) return -1;

    pt_mul(&r, priv, &q);
    uint8_t y[32];
    if (pt_to_bytes(shared, y, &r) < 0) return -1;
    return 0;
}
