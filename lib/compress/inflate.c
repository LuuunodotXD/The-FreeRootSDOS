// inflate.c - descompressao deflate / gzip para o 80386.
//
// Por que e rapido num 386 (sem cache, sem pipeline decente, 6 registradores):
//   * Huffman por tabela: uma busca de 9 bits (litlen) / 6 bits (dist) resolve quase todos os
//     simbolos; os codigos mais longos caem numa subtabela (mesmo esquema do zlib). Nada de
//     decodificar bit a bit.
//   * O buffer de bits tem 32 bits e e reabastecido de 16 em 16 bits (um movzwl), so quando falta.
//   * O laco rapido nao confere limites a cada passo: confere uma vez por simbolo "a folga" de
//     entrada (8 bytes) e de saida (262 bytes). So o finalzinho usa o caminho lento.
//   * Copia de repeticoes por dwords (o x86 aceita acesso desalinhado); distancia 1 vira
//     preenchimento por dword; distancia 2 e 3 sao copiados byte a byte.
//   * Nada de multiplicacao, divisao, cmov, bswap (nao existem no 386) e nada de memcpy/memset.
//   * Modo buffer: decodifica direto no destino, a propria saida serve de janela (zero copias).
//   * Modo stream: janela de 32 KB + 32 KB de trabalho; a cada ~32 KB o que ja esta pronto vai
//     para o callback e a historia (32 KB) e deslizada com um unico "rep movsl".
//   * CRC32 slice-by-4: 4 bytes por passo.
#include <stdint.h>
#include "inflate.h"
#include "kmalloc.h"

typedef uint32_t __attribute__((may_alias, aligned(1))) u32u;
typedef uint16_t __attribute__((may_alias, aligned(1))) u16u;

// ---------------------------------------------------------------- erros
const char *inflate_strerror(int c) {
    switch (c) {
        case INF_OK:      return "ok";
        case INF_EDATA:   return "dados compactados invalidos";
        case INF_EINPUT:  return "arquivo compactado cortado";
        case INF_EOUTPUT: return "saida grande demais";
        case INF_ENOMEM:  return "sem memoria";
        case INF_ESINK:   return "erro ao gravar a saida";
        case INF_EHEADER: return "nao e um arquivo gzip";
        case INF_ECRC:    return "CRC ou tamanho nao bate (arquivo danificado)";
    }
    return "erro desconhecido";
}

// ---------------------------------------------------------------- CRC32 (slice-by-4)
static uint32_t crct[4][256];
static int crc_ready;

static void crc_init(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
        crct[0][i] = c;
    }
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = crct[0][i];
        for (int t = 1; t < 4; t++) { c = crct[0][c & 0xFF] ^ (c >> 8); crct[t][i] = c; }
    }
    crc_ready = 1;
}

uint32_t crc32_update(uint32_t crc, const uint8_t *p, uint32_t n) {
    if (!crc_ready) crc_init();
    crc = ~crc;
    while (n && ((uintptr_t)p & 3)) { crc = crct[0][(crc ^ *p++) & 0xFF] ^ (crc >> 8); n--; }   // alinha: no 386 dword desalinhado custa mais
    while (n >= 4) {
        crc ^= *(const uint32_t *)p;
        crc = crct[3][crc & 0xFF] ^ crct[2][(crc >> 8) & 0xFF] ^ crct[1][(crc >> 16) & 0xFF] ^ crct[0][crc >> 24];
        p += 4; n -= 4;
    }
    while (n--) crc = crct[0][(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

// ---------------------------------------------------------------- tabelas de Huffman
// op: 0 = literal | 1..15 = ligacao para subtabela (op = bits de indice) | 16+n = base com n bits extras
//     32+64 = fim de bloco | 64 = invalido
typedef struct { uint8_t op; uint8_t bits; uint16_t val; } code_t;

#define ENOUGH_LENS   852      // maximos possiveis para raiz 9 / 15 bits e 286 simbolos (calculados pelo zlib)
#define ENOUGH_DISTS  592      // idem raiz 6, 30 simbolos
#define LENBITS       9
#define DISTBITS      6

enum { T_CODES, T_LENS, T_DISTS };

static const uint16_t lbase[31] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258,0,0 };
static const uint8_t  lext[31]  = { 16,16,16,16,16,16,16,16,17,17,17,17,18,18,18,18,19,19,19,19,20,20,20,20,21,21,21,21,16,64,64 };
static const uint16_t dbase[32] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577,0,0 };
static const uint8_t  dext[32]  = { 16,16,16,16,17,17,18,18,19,19,20,20,21,21,22,22,23,23,24,24,25,25,26,26,27,27,28,28,29,29,64,64 };

// Monta a tabela de decodificacao para 'codes' simbolos com os comprimentos em lens[].
// *table avanca ate o fim do que foi usado; *bits = bits da tabela raiz. 0 = ok, <0 = codigo invalido
// (excesso ou falta de codigos), 1 = nao coube.
static int build_table(int type, const uint16_t *lens, unsigned codes, code_t **table, unsigned *bits, uint16_t *work) {
    unsigned len, sym, min, max, root, curr, drop;
    int left;
    unsigned used, huff, incr, fill, low, mask;
    code_t here, *next;
    const uint16_t *base;
    const uint8_t *extra8 = 0;
    unsigned match;
    uint16_t count[16], offs[16];

    for (len = 0; len <= 15; len++) count[len] = 0;
    for (sym = 0; sym < codes; sym++) count[lens[sym]]++;

    root = *bits;
    for (max = 15; max >= 1; max--) if (count[max] != 0) break;
    if (root > max) root = max;
    if (max == 0) {                                  // nenhum codigo: tabela de "invalido"
        here.op = 64; here.bits = 1; here.val = 0;
        *(*table)++ = here; *(*table)++ = here;
        *bits = 1;
        return 0;
    }
    for (min = 1; min < max; min++) if (count[min] != 0) break;
    if (root < min) root = min;

    left = 1;
    for (len = 1; len <= 15; len++) {
        left <<= 1;
        left -= count[len];
        if (left < 0) return -1;                     // mais codigos do que cabe
    }
    if (left > 0 && (type == T_CODES || max != 1)) return -1;   // conjunto incompleto

    offs[1] = 0;
    for (len = 1; len < 15; len++) offs[len + 1] = (uint16_t)(offs[len] + count[len]);
    for (sym = 0; sym < codes; sym++) if (lens[sym] != 0) work[offs[lens[sym]]++] = (uint16_t)sym;

    switch (type) {
        case T_CODES: base = work; extra8 = 0; match = 20; break;
        case T_LENS:  base = lbase; extra8 = lext; match = 257; break;
        default:      base = dbase; extra8 = dext; match = 0; break;
    }

    huff = 0; sym = 0; len = min;
    next = *table; curr = root; drop = 0; low = (unsigned)-1;
    used = 1u << root; mask = used - 1;
    if ((type == T_LENS && used > ENOUGH_LENS) || (type == T_DISTS && used > ENOUGH_DISTS)) return 1;

    for (;;) {
        here.bits = (uint8_t)(len - drop);
        if ((unsigned)work[sym] + 1 < match) { here.op = 0; here.val = work[sym]; }
        else if ((unsigned)work[sym] >= match) {
            if (type == T_LENS) { here.op = extra8[work[sym] - 257]; here.val = base[work[sym] - 257]; }
            else                { here.op = extra8[work[sym]];       here.val = base[work[sym]]; }
        } else { here.op = 32 + 64; here.val = 0; }

        incr = 1u << (len - drop);
        fill = 1u << curr;
        min = fill;                                  // (reaproveita 'min' como tamanho da subtabela)
        do { fill -= incr; next[(huff >> drop) + fill] = here; } while (fill != 0);

        incr = 1u << (len - 1);                      // proximo codigo (incrementa o codigo invertido)
        while (huff & incr) incr >>= 1;
        if (incr != 0) { huff &= incr - 1; huff += incr; } else huff = 0;

        sym++;
        if (--(count[len]) == 0) {
            if (len == max) break;
            len = lens[work[sym]];
        }

        if (len > root && (huff & mask) != low) {    // comecou uma subtabela
            if (drop == 0) drop = root;
            next += min;
            curr = len - drop;
            left = (int)(1u << curr);
            while (curr + drop < max) {
                left -= count[curr + drop];
                if (left <= 0) break;
                curr++;
                left <<= 1;
            }
            used += 1u << curr;
            if ((type == T_LENS && used > ENOUGH_LENS) || (type == T_DISTS && used > ENOUGH_DISTS)) return 1;
            low = huff & mask;
            (*table)[low].op = (uint8_t)curr;
            (*table)[low].bits = (uint8_t)root;
            (*table)[low].val = (uint16_t)(next - *table);
        }
    }
    if (huff != 0) { here.op = 64; here.bits = (uint8_t)(len - drop); here.val = 0; next[huff] = here; }
    *table += used;
    *bits = root;
    return 0;
}

// Tabelas fixas (blocos tipo 1), montadas na primeira vez
static code_t lenfix[544], distfix[32];
static int    fixed_ready;

static void build_fixed(uint16_t *lens, uint16_t *work) {
    unsigned sym;
    code_t *next; unsigned bits;
    for (sym = 0; sym < 144; sym++) lens[sym] = 8;
    for (; sym < 256; sym++) lens[sym] = 9;
    for (; sym < 280; sym++) lens[sym] = 7;
    for (; sym < 288; sym++) lens[sym] = 8;
    next = lenfix; bits = 9;
    build_table(T_LENS, lens, 288, &next, &bits, work);
    for (sym = 0; sym < 32; sym++) lens[sym] = 5;
    next = distfix; bits = 5;
    build_table(T_DISTS, lens, 32, &next, &bits, work);
    fixed_ready = 1;
}

// ---------------------------------------------------------------- estado
#define HIST   32768u
#define CHUNK  32768u
#define WSLACK 512u                    // folga na janela: o laco rapido para 262 bytes antes do fim

typedef struct {
    const uint8_t *in, *inend;
    uint32_t hold;
    unsigned bits;
    uint8_t *out, *obuf, *oend, *flushed;
    inf_sink_fn sink; void *ud;
    int stream;
    uint32_t emitted;                  // bytes ja entregues ao sink
    const code_t *lcode, *dcode;
    unsigned lbits, dbits;
    code_t   codes[ENOUGH_LENS + ENOUGH_DISTS];
    uint16_t lens[320];
    uint16_t work[320];
} inf_t;

static inline void copy_fwd(void *d, const void *s, uint32_t n) {
    uint32_t w = n >> 2;
    asm volatile ("cld\n\trep movsl" : "+D"(d), "+S"(s), "+c"(w) : : "memory");
    n &= 3;
    asm volatile ("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
}

// Entrega o que esta pronto ao sink e (se nao for o fim) desliza a historia para o comeco da janela
static int flush(inf_t *s, int final) {
    uint32_t n = (uint32_t)(s->out - s->flushed);
    if (n && s->sink(s->flushed, n, s->ud)) return INF_ESINK;
    s->emitted += n;
    if (final) { s->flushed = s->out; return 0; }
    uint32_t have = (uint32_t)(s->out - s->obuf);
    uint32_t keep = have < HIST ? have : HIST;
    if (keep) copy_fwd(s->obuf, s->out - keep, keep);   // origem sempre acima do destino e sem sobreposicao (janela >= 2*HIST)
    s->out = s->obuf + keep;
    s->flushed = s->out;
    return 0;
}

// ---------------------------------------------------------------- leitura de bits (caminho lento)
static inline int fill_to(inf_t *s, unsigned n) {
    while (s->bits < n) {
        if (s->in >= s->inend) return -1;
        s->hold |= (uint32_t)*s->in++ << s->bits;
        s->bits += 8;
    }
    return 0;
}

static inline int getbits(inf_t *s, unsigned n, uint32_t *v) {
    if (fill_to(s, n)) return INF_EINPUT;
    *v = s->hold & ((1u << n) - 1);
    s->hold >>= n;
    s->bits -= n;
    return 0;
}

// Decodifica um simbolo da tabela (com subtabelas). Falta de entrada so e erro se o codigo realmente
// precisava dos bits que nao existem.
static int dsym(inf_t *s, const code_t *tab, unsigned rbits, code_t *res) {
    while (s->bits <= 24 && s->in < s->inend) { s->hold |= (uint32_t)*s->in++ << s->bits; s->bits += 8; }
    code_t h = tab[s->hold & ((1u << rbits) - 1)];
    if (h.bits > s->bits) return INF_EINPUT;
    s->hold >>= h.bits; s->bits -= h.bits;
    while (h.op != 0 && (h.op & 0xF0) == 0) {          // ligacao para subtabela
        h = tab[h.val + (s->hold & ((1u << h.op) - 1))];
        if (h.bits > s->bits) return INF_EINPUT;
        s->hold >>= h.bits; s->bits -= h.bits;
    }
    *res = h;
    return 0;
}

// Um simbolo completo, com todas as conferencias. Devolve 0 = continua, 1 = fim de bloco, <0 = erro
static int slow_one(inf_t *s) {
    code_t h; int r;
    uint32_t v;
    if ((r = dsym(s, s->lcode, s->lbits, &h)) != 0) return r;
    if (h.op == 0) {
        if (s->out >= s->oend) return INF_EOUTPUT;
        *s->out++ = (uint8_t)h.val;
        return 0;
    }
    if (h.op & 16) {
        uint32_t len = h.val;
        unsigned n = h.op & 15;
        if (n) { if ((r = getbits(s, n, &v)) != 0) return r; len += v; }
        code_t d;
        if ((r = dsym(s, s->dcode, s->dbits, &d)) != 0) return r;
        if (!(d.op & 16)) return INF_EDATA;
        uint32_t dist = d.val;
        n = d.op & 15;
        if (n) { if ((r = getbits(s, n, &v)) != 0) return r; dist += v; }
        if (dist > (uint32_t)(s->out - s->obuf)) return INF_EDATA;
        if (len > (uint32_t)(s->oend - s->out)) return INF_EOUTPUT;
        const uint8_t *from = s->out - dist;
        uint8_t *o = s->out;
        while (len--) *o++ = *from++;
        s->out = o;
        return 0;
    }
    if (h.op & 64) { if (h.op & 32) return 1; return INF_EDATA; }
    return INF_EDATA;
}

// ---------------------------------------------------------------- laco rapido
// Roda enquanto houver folga (8 bytes de entrada, 262 de saida). Devolve 0 = fim de bloco,
// 1 = acabou a folga (continua no lento / descarrega), <0 = erro.
#define REFILL16()  do { hold |= (uint32_t)(*(const u16u *)in) << bits; in += 2; bits += 16; } while (0)

static int codes_fast(inf_t *s) {
    const uint8_t *in = s->in;
    const uint8_t *last = s->inend - 8;
    uint8_t *out = s->out;
    uint8_t *const obuf = s->obuf;
    uint8_t *const oend = s->oend;
    uint32_t hold = s->hold;
    unsigned bits = s->bits;
    const code_t *const lc = s->lcode;
    const code_t *const dc = s->dcode;
    const unsigned lmask = (1u << s->lbits) - 1;
    const unsigned dmask = (1u << s->dbits) - 1;
    int ret = 1;
    code_t here;
    unsigned op;
    uint32_t len, dist;

    do {
        if (bits < 16) REFILL16();
        here = lc[hold & lmask];
    dolen:
        op = here.bits; hold >>= op; bits -= op;
        op = here.op;
        if (op == 0) { *out++ = (uint8_t)here.val; continue; }
        if (op & 16) {
            len = here.val;
            op &= 15;
            if (op) {
                if (bits < op) REFILL16();
                len += hold & ((1u << op) - 1);
                hold >>= op; bits -= op;
            }
            if (bits < 16) REFILL16();
            here = dc[hold & dmask];
        dodist:
            op = here.bits; hold >>= op; bits -= op;
            op = here.op;
            if (op & 16) {
                dist = here.val;
                op &= 15;
                if (op) {
                    if (bits < op) REFILL16();
                    dist += hold & ((1u << op) - 1);
                    hold >>= op; bits -= op;
                }
                if (dist > (uint32_t)(out - obuf)) { ret = INF_EDATA; break; }
                {
                    const uint8_t *from = out - dist;
                    uint8_t *end = out + len;
                    if (dist >= 4) {
                        do { *(u32u *)out = *(const u32u *)from; out += 4; from += 4; } while (out < end);
                        out = end;                      // (as ate 3 bytes escritos a mais serao sobrescritos)
                    } else if (dist == 1) {
                        uint32_t c = *from; c |= c << 8; c |= c << 16;
                        do { *(u32u *)out = c; out += 4; } while (out < end);
                        out = end;
                    } else {
                        do { *out++ = *from++; } while (out < end);
                    }
                }
            } else if ((op & 64) == 0) {
                here = dc[here.val + (hold & ((1u << op) - 1))];
                goto dodist;
            } else { ret = INF_EDATA; break; }          // codigo de distancia invalido
        } else if ((op & 64) == 0) {
            here = lc[here.val + (hold & ((1u << op) - 1))];
            goto dolen;
        } else if (op & 32) { ret = 0; break; }         // fim de bloco
        else { ret = INF_EDATA; break; }                // codigo de literal/tamanho invalido
    } while (in <= last && (uint32_t)(oend - out) >= 262);

    s->in = in; s->out = out; s->hold = hold; s->bits = bits;
    return ret;
}

// Decodifica o bloco atual ate o fim de bloco
static int inf_codes(inf_t *s) {
    for (;;) {
        if (s->inend - s->in >= 8 && (uint32_t)(s->oend - s->out) >= 262) {
            int r = codes_fast(s);
            if (r != 1) return r;
        }
        if (s->stream && (uint32_t)(s->oend - s->out) < 262) {
            int r = flush(s, 0);
            if (r) return r;
            continue;
        }
        int r = slow_one(s);
        if (r == 1) return 0;
        if (r < 0) return r;
    }
}

// ---------------------------------------------------------------- blocos
static int do_stored(inf_t *s) {
    unsigned drop = s->bits & 7;                      // joga fora os bits ate o byte
    s->hold >>= drop; s->bits -= drop;
    s->in -= s->bits >> 3;                            // devolve os bytes inteiros que estavam no buffer
    s->hold = 0; s->bits = 0;
    if (s->inend - s->in < 4) return INF_EINPUT;
    uint32_t len = s->in[0] | (s->in[1] << 8);
    uint32_t nlen = s->in[2] | (s->in[3] << 8);
    if ((len ^ 0xFFFFu) != nlen) return INF_EDATA;
    s->in += 4;
    if ((uint32_t)(s->inend - s->in) < len) return INF_EINPUT;
    while (len) {
        uint32_t room = (uint32_t)(s->oend - s->out);
        if (room == 0) {
            if (!s->stream) return INF_EOUTPUT;
            int r = flush(s, 0);
            if (r) return r;
            continue;
        }
        uint32_t n = len < room ? len : room;
        copy_fwd(s->out, s->in, n);
        s->out += n; s->in += n; len -= n;
    }
    return 0;
}

static int do_dynamic(inf_t *s) {
    static const uint8_t order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
    uint32_t v;
    int r;
    unsigned nlen, ndist, ncode, i;
    if ((r = getbits(s, 5, &v))) return r;  nlen = v + 257;
    if ((r = getbits(s, 5, &v))) return r;  ndist = v + 1;
    if ((r = getbits(s, 4, &v))) return r;  ncode = v + 4;
    if (nlen > 286 || ndist > 30) return INF_EDATA;
    for (i = 0; i < 19; i++) s->lens[i] = 0;
    for (i = 0; i < ncode; i++) { if ((r = getbits(s, 3, &v))) return r; s->lens[order[i]] = (uint16_t)v; }

    code_t *next = s->codes;
    unsigned bits = 7;
    if (build_table(T_CODES, s->lens, 19, &next, &bits, s->work)) return INF_EDATA;
    const code_t *lencode = s->codes;
    unsigned lenbits = bits;

    uint16_t cl[320];                                   // comprimentos lidos (nlen + ndist <= 316)
    unsigned have = 0, total = nlen + ndist;
    while (have < total) {
        code_t h;
        while (s->bits <= 24 && s->in < s->inend) { s->hold |= (uint32_t)*s->in++ << s->bits; s->bits += 8; }
        h = lencode[s->hold & ((1u << lenbits) - 1)];
        if (h.bits > s->bits) return INF_EINPUT;
        s->hold >>= h.bits; s->bits -= h.bits;
        unsigned sym = h.val;
        if (sym < 16) { cl[have++] = (uint16_t)sym; continue; }
        unsigned rep, val = 0;
        if (sym == 16) {
            if (have == 0) return INF_EDATA;
            val = cl[have - 1];
            if ((r = getbits(s, 2, &v))) return r;  rep = 3 + v;
        } else if (sym == 17) {
            if ((r = getbits(s, 3, &v))) return r;  rep = 3 + v;
        } else {
            if ((r = getbits(s, 7, &v))) return r;  rep = 11 + v;
        }
        if (have + rep > total) return INF_EDATA;
        while (rep--) cl[have++] = (uint16_t)val;
    }
    if (cl[256] == 0) return INF_EDATA;                 // sem codigo de fim de bloco

    next = s->codes;
    s->lbits = LENBITS;
    if (build_table(T_LENS, cl, nlen, &next, &s->lbits, s->work)) return INF_EDATA;
    s->lcode = s->codes;
    s->dcode = next;
    s->dbits = DISTBITS;
    if (build_table(T_DISTS, cl + nlen, ndist, &next, &s->dbits, s->work)) return INF_EDATA;
    return 0;
}

// Um fluxo deflate inteiro. Para no ultimo bloco; devolve os bytes de entrada nao usados ao 'in'.
static int inf_run(inf_t *s) {
    uint32_t last, type;
    int r;
    do {
        if ((r = getbits(s, 1, &last))) return r;
        if ((r = getbits(s, 2, &type))) return r;
        if (type == 0) {
            if ((r = do_stored(s))) return r;
            continue;
        }
        if (type == 1) {
            if (!fixed_ready) build_fixed(s->lens, s->work);
            s->lcode = lenfix; s->lbits = 9;
            s->dcode = distfix; s->dbits = 5;
        } else if (type == 2) {
            if ((r = do_dynamic(s))) return r;
        } else return INF_EDATA;
        if ((r = inf_codes(s))) return r;
    } while (!last);
    // alinha ao byte e devolve os bytes que sobraram no buffer de bits
    s->hold >>= (s->bits & 7); s->bits -= (s->bits & 7);
    s->in -= s->bits >> 3;
    s->hold = 0; s->bits = 0;
    return 0;
}

static void init_common(inf_t *s, const uint8_t *src, uint32_t srclen) {
    s->in = src; s->inend = src + srclen;
    s->hold = 0; s->bits = 0;
    s->emitted = 0;
}

int inflate_buf(const uint8_t *src, uint32_t srclen, uint8_t *dst, uint32_t dstcap, uint32_t *outlen, uint32_t *used) {
    inf_t *s = (inf_t *)kmalloc(sizeof(inf_t));
    if (!s) return INF_ENOMEM;
    init_common(s, src, srclen);
    s->stream = 0; s->sink = 0; s->ud = 0;
    s->obuf = s->out = s->flushed = dst;
    s->oend = dst + dstcap;
    int r = inf_run(s);
    if (outlen) *outlen = (uint32_t)(s->out - dst);
    if (used) *used = (uint32_t)(s->in - src);
    kfree(s);
    return r;
}

// Janela do modo stream
static uint8_t *win_alloc(void) { return (uint8_t *)kmalloc(HIST + CHUNK + WSLACK); }

static int run_stream(inf_t *s, uint8_t *win) {
    s->stream = 1;
    s->obuf = s->out = s->flushed = win;
    s->oend = win + HIST + CHUNK + WSLACK;
    s->emitted = 0;
    int r = inf_run(s);
    if (r == 0) r = flush(s, 1);
    return r;
}

int inflate_stream(const uint8_t *src, uint32_t srclen, inf_sink_fn sink, void *ud, uint32_t *outlen, uint32_t *used) {
    inf_t *s = (inf_t *)kmalloc(sizeof(inf_t));
    uint8_t *win = win_alloc();
    if (!s || !win) { if (s) kfree(s); if (win) kfree(win); return INF_ENOMEM; }
    init_common(s, src, srclen);
    s->sink = sink; s->ud = ud;
    int r = run_stream(s, win);
    if (outlen) *outlen = s->emitted;
    if (used) *used = (uint32_t)(s->in - src);
    kfree(win); kfree(s);
    return r;
}

// ---------------------------------------------------------------- gzip
#define GZ_FHCRC     2
#define GZ_FEXTRA    4
#define GZ_FNAME     8
#define GZ_FCOMMENT 16

// Le o cabecalho em p[0..n). *hlen = tamanho do cabecalho. name (opcional) recebe o FNAME.
static int gz_header(const uint8_t *p, uint32_t n, uint32_t *hlen, char *name, int namemax) {
    if (name && namemax > 0) name[0] = 0;
    if (n < 10 || p[0] != 0x1F || p[1] != 0x8B || p[2] != 8) return INF_EHEADER;
    unsigned flg = p[3];
    if (flg & 0xE0) return INF_EHEADER;
    uint32_t pos = 10;
    if (flg & GZ_FEXTRA) {
        if (n - pos < 2) return INF_EINPUT;
        uint32_t xlen = p[pos] | (p[pos + 1] << 8);
        pos += 2;
        if (n - pos < xlen) return INF_EINPUT;
        pos += xlen;
    }
    if (flg & GZ_FNAME) {
        int k = 0;
        for (;;) {
            if (pos >= n) return INF_EINPUT;
            uint8_t c = p[pos++];
            if (c == 0) break;
            if (name && k < namemax - 1) name[k++] = (char)c;
        }
        if (name && namemax > 0) name[k] = 0;
    }
    if (flg & GZ_FCOMMENT) {
        for (;;) {
            if (pos >= n) return INF_EINPUT;
            if (p[pos++] == 0) break;
        }
    }
    if (flg & GZ_FHCRC) {
        if (n - pos < 2) return INF_EINPUT;
        uint32_t want = p[pos] | (p[pos + 1] << 8);
        if ((crc32_update(0, p, pos) & 0xFFFFu) != want) return INF_EHEADER;
        pos += 2;
    }
    *hlen = pos;
    return 0;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

int gzip_peek(const uint8_t *src, uint32_t srclen, uint32_t *isize, char *name, int namemax) {
    uint32_t h;
    int r = gz_header(src, srclen, &h, name, namemax);
    if (r) return r;
    if (srclen < h + 8) return INF_EINPUT;
    if (isize) *isize = rd32(src + srclen - 4);       // (o trailer do ultimo membro)
    return 0;
}

// Tem outro membro gzip logo depois?
static int more_members(const uint8_t *p, uint32_t n) { return n >= 18 && p[0] == 0x1F && p[1] == 0x8B; }

int gunzip_buf(const uint8_t *src, uint32_t srclen, uint8_t *dst, uint32_t dstcap, uint32_t *outlen) {
    uint32_t pos = 0, outpos = 0;
    int first = 1;
    inf_t *s = (inf_t *)kmalloc(sizeof(inf_t));
    if (!s) return INF_ENOMEM;
    int r = 0;
    while (first || more_members(src + pos, srclen - pos)) {
        uint32_t h;
        if ((r = gz_header(src + pos, srclen - pos, &h, 0, 0))) break;
        init_common(s, src + pos + h, srclen - pos - h);
        s->stream = 0; s->sink = 0; s->ud = 0;
        s->obuf = s->out = s->flushed = dst + outpos;       // cada membro comeca "do zero" (a historia nao atravessa membros)
        s->oend = dst + dstcap;
        if ((r = inf_run(s))) break;
        uint32_t got = (uint32_t)(s->out - (dst + outpos));
        uint32_t used = (uint32_t)(s->in - (src + pos));
        if (srclen - pos < used + 8) { r = INF_EINPUT; break; }
        const uint8_t *tr = src + pos + used;
        if (rd32(tr) != crc32_update(0, dst + outpos, got) || rd32(tr + 4) != got) { r = INF_ECRC; break; }
        outpos += got;
        pos += used + 8;
        first = 0;
    }
    if (outlen) *outlen = outpos;
    kfree(s);
    return r;
}

typedef struct { inf_sink_fn user; void *ud; uint32_t crc; } crcsink_t;

static int crc_sink(const uint8_t *b, uint32_t n, void *ud) {
    crcsink_t *c = (crcsink_t *)ud;
    c->crc = crc32_update(c->crc, b, n);
    return c->user(b, n, c->ud);
}

int gunzip_stream(const uint8_t *src, uint32_t srclen, inf_sink_fn sink, void *ud, uint32_t *outlen) {
    uint32_t pos = 0, total = 0;
    int first = 1, r = 0;
    inf_t *s = (inf_t *)kmalloc(sizeof(inf_t));
    uint8_t *win = win_alloc();
    if (!s || !win) { if (s) kfree(s); if (win) kfree(win); return INF_ENOMEM; }
    while (first || more_members(src + pos, srclen - pos)) {
        uint32_t h;
        if ((r = gz_header(src + pos, srclen - pos, &h, 0, 0))) break;
        crcsink_t cs = { sink, ud, 0 };
        init_common(s, src + pos + h, srclen - pos - h);
        s->sink = crc_sink; s->ud = &cs;
        if ((r = run_stream(s, win))) break;
        uint32_t used = (uint32_t)(s->in - (src + pos));
        if (srclen - pos < used + 8) { r = INF_EINPUT; break; }
        const uint8_t *tr = src + pos + used;
        if (rd32(tr) != cs.crc || rd32(tr + 4) != s->emitted) { r = INF_ECRC; break; }
        total += s->emitted;
        pos += used + 8;
        first = 0;
    }
    if (outlen) *outlen = total;
    kfree(win); kfree(s);
    return r;
}
