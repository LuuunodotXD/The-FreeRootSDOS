// deflate.c - gzip compressor for the 386.
// The whole input lives in RAM, so matches look straight into the source: no sliding window copies.
// Hash chains use a 32-bit head table and 16-bit "distance to previous" links, lazy matching follows
// zlib's per-level tuning, and every block picks the cheapest of stored / fixed / dynamic Huffman.
// Nothing here needs multiply, divide or libc.
#include <stdint.h>
#include "deflate.h"
#include "kmalloc.h"

#define WSIZE   32768u
#define WMASK   (WSIZE - 1)
#define MAXDIST (WSIZE - 262)
#define HBITS   14
#define HSIZE   (1u << HBITS)
#define LITBUF  16384u
#define OUTBUF  4096u

static const struct { uint16_t good, lazy, nice, chain; } cfgt[10] = {
    {0,0,0,0}, {4,4,8,4}, {4,5,16,8}, {4,6,32,32}, {4,4,16,16},
    {8,16,32,32}, {8,16,128,128}, {8,32,128,256}, {32,128,258,1024}, {32,258,258,4096}
};

static const uint16_t lbase_[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
static const uint8_t  lext_[29]  = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
static const uint16_t dbase_[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
static const uint8_t  dext_[30]  = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
static const uint8_t  clorder[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};

static uint8_t lcode_tab[256], dcode_tab[512];
static uint8_t  flen[288], fdlen[30];
static uint16_t fcode[288], fdcode[30];
static int tabs_ready;

typedef struct {
    const uint8_t *src; uint32_t n;
    inf_sink_fn sink; void *ud; int err;
    uint32_t bb; unsigned bn;
    uint32_t outn, outtotal;
    uint32_t blk_start, nsym;
    uint32_t good, lazy, nice, chain;
    uint32_t lfreq[286], dfreq[30];
    uint32_t head[HSIZE];
    uint16_t prev[WSIZE];
    uint16_t dd[LITBUF];
    uint8_t  lc[LITBUF];
    uint8_t  out[OUTBUF];
} dfl_t;

// ---- output ---------------------------------------------------------------------------------
static void flushout(dfl_t *c) {
    if (c->outn && !c->err && c->sink(c->out, c->outn, c->ud)) c->err = INF_ESINK;
    c->outtotal += c->outn;
    c->outn = 0;
}
static inline void putbyte(dfl_t *c, unsigned b) {
    if (c->outn == OUTBUF) flushout(c);
    c->out[c->outn++] = (uint8_t)b;
}
static void putbits(dfl_t *c, uint32_t v, unsigned n) {          // n <= 16
    c->bb |= v << c->bn; c->bn += n;
    while (c->bn >= 8) { putbyte(c, c->bb & 255); c->bb >>= 8; c->bn -= 8; }
}
static void align8(dfl_t *c) { if (c->bn) putbits(c, 0, 8 - c->bn); }

// ---- Huffman --------------------------------------------------------------------------------
// Lengths limited to 'limit' bits. Two-queue Huffman on the sorted symbols, then the usual
// "push the overflow down" repair when something comes out too deep.
static void build_lens(const uint32_t *freq, int n, int limit, uint8_t *len) {
    int idx[288], m = 0, i, j;
    for (i = 0; i < n; i++) { len[i] = 0; if (freq[i]) idx[m++] = i; }
    if (m == 0) return;
    if (m == 1) { len[idx[0]] = 1; return; }
    for (i = 1; i < m; i++) {                                    // insertion sort, ascending freq
        int v = idx[i];
        for (j = i - 1; j >= 0 && freq[idx[j]] > freq[v]; j--) idx[j + 1] = idx[j];
        idx[j + 1] = v;
    }
    uint32_t w[576]; uint16_t par[576]; uint8_t dep[576];
    for (i = 0; i < m; i++) w[i] = freq[idx[i]];
    int li = 0, ni = m, nx = m;
    for (int k = 0; k < m - 1; k++) {
        int a, b;
        if (li < m && (ni >= nx || w[li] <= w[ni])) a = li++; else a = ni++;
        if (li < m && (ni >= nx || w[li] <= w[ni])) b = li++; else b = ni++;
        w[nx] = w[a] + w[b]; par[a] = par[b] = (uint16_t)nx; nx++;
    }
    dep[nx - 1] = 0;
    for (i = nx - 2; i >= 0; i--) dep[i] = (uint8_t)(dep[par[i]] + 1);
    uint32_t cnt[40] = {0};
    for (i = 0; i < m; i++) cnt[dep[i] > limit ? limit : dep[i]]++;
    uint32_t total = 0;
    for (i = 1; i <= limit; i++) total += cnt[i] << (limit - i);
    while (total > (1u << limit)) {                              // over-subscribed: lengthen something
        cnt[limit]--;
        for (i = limit - 1; i > 0; i--) if (cnt[i]) { cnt[i]--; cnt[i + 1] += 2; break; }
        total--;
    }
    int p = 0;                                                   // rarest symbols get the longest codes
    for (i = limit; i >= 1; i--) for (uint32_t k = cnt[i]; k; k--) len[idx[p++]] = (uint8_t)i;
}

static void gen_codes(const uint8_t *len, int n, uint16_t *code) {
    uint16_t cnt[16] = {0}, next[16];
    int i; unsigned b, c = 0;
    for (i = 0; i < n; i++) cnt[len[i]]++;
    cnt[0] = 0;
    for (b = 1; b <= 15; b++) { c = (c + cnt[b - 1]) << 1; next[b] = (uint16_t)c; }
    for (i = 0; i < n; i++) {
        unsigned l = len[i], v, r = 0;
        if (!l) { code[i] = 0; continue; }
        v = next[l]++;
        for (b = 0; b < l; b++) { r = (r << 1) | (v & 1); v >>= 1; }
        code[i] = (uint16_t)r;
    }
}

static void init_tabs(void) {
    int i, d;
    for (i = 0; i < 29; i++) for (d = 0; d < (1 << lext_[i]); d++) if (lbase_[i] - 3 + d < 256) lcode_tab[lbase_[i] - 3 + d] = (uint8_t)i;
    lcode_tab[255] = 28;
    for (i = 0; i < 30; i++)
        for (d = 0; d < (1 << dext_[i]); d++) {
            unsigned dist = dbase_[i] + d;
            if (dist <= 256) dcode_tab[dist - 1] = (uint8_t)i; else dcode_tab[256 + ((dist - 1) >> 7)] = (uint8_t)i;
        }
    for (i = 0; i < 144; i++) flen[i] = 8;
    for (; i < 256; i++) flen[i] = 9;
    for (; i < 280; i++) flen[i] = 7;
    for (; i < 288; i++) flen[i] = 8;
    for (i = 0; i < 30; i++) fdlen[i] = 5;
    gen_codes(flen, 288, fcode);
    gen_codes(fdlen, 30, fdcode);
    tabs_ready = 1;
}
static inline unsigned dcode_of(uint32_t d) { return d <= 256 ? dcode_tab[d - 1] : dcode_tab[256 + ((d - 1) >> 7)]; }

// ---- blocks ---------------------------------------------------------------------------------
static void write_stored(dfl_t *c, int last, uint32_t start, uint32_t len) {
    do {
        uint32_t n = len > 65535 ? 65535 : len;
        putbits(c, last && n == len, 1); putbits(c, 0, 2); align8(c);
        putbyte(c, n & 255); putbyte(c, n >> 8); putbyte(c, ~n & 255); putbyte(c, (~n >> 8) & 255);
        for (uint32_t i = 0; i < n; i++) putbyte(c, c->src[start + i]);
        start += n; len -= n;
    } while (len);
}

static int rle_lens(const uint8_t *l, int n, uint8_t *ts, uint8_t *te) {
    int nt = 0, i = 0;
    while (i < n) {
        int v = l[i], run = 1;
        while (i + run < n && l[i + run] == v) run++;
        i += run;
        if (v == 0) {
            while (run >= 11) { int r = run > 138 ? 138 : run; ts[nt] = 18; te[nt++] = (uint8_t)(r - 11); run -= r; }
            if (run >= 3) { ts[nt] = 17; te[nt++] = (uint8_t)(run - 3); run = 0; }
            while (run-- > 0) { ts[nt] = 0; te[nt++] = 0; }
        } else {
            ts[nt] = (uint8_t)v; te[nt++] = 0; run--;
            while (run >= 3) { int r = run > 6 ? 6 : run; ts[nt] = 16; te[nt++] = (uint8_t)(r - 3); run -= r; }
            while (run-- > 0) { ts[nt] = (uint8_t)v; te[nt++] = 0; }
        }
    }
    return nt;
}

static void emit_syms(dfl_t *c, const uint16_t *lcode, const uint8_t *llen, const uint16_t *dcode, const uint8_t *dlen) {
    for (uint32_t i = 0; i < c->nsym; i++) {
        unsigned d = c->dd[i], x = c->lc[i];
        if (d == 0) { putbits(c, lcode[x], llen[x]); continue; }
        unsigned lc = lcode_tab[x];
        putbits(c, lcode[257 + lc], llen[257 + lc]);
        if (lext_[lc]) putbits(c, (x + 3) - lbase_[lc], lext_[lc]);
        unsigned dc = dcode_of(d);
        putbits(c, dcode[dc], dlen[dc]);
        if (dext_[dc]) putbits(c, d - dbase_[dc], dext_[dc]);
    }
    putbits(c, lcode[256], llen[256]);
}

static void flush_block(dfl_t *c, uint32_t end, int last) {
    uint32_t start = c->blk_start, len = end - start, i;
    uint8_t ll[288], dl[30], cl[19], tmp[320], ts[320], te[320];
    uint16_t lcod[288], dcod[30], clcod[19];
    uint32_t clf[19] = {0};
    c->lfreq[256] = 1;
    build_lens(c->lfreq, 286, 15, ll);
    ll[286] = ll[287] = 0;                 // build_lens so preenche 286; gen_codes le 288 (sem isso entrava lixo da pilha)
    if (!c->dfreq[0] && !c->dfreq[1]) { int any = 0; for (i = 0; i < 30; i++) any |= c->dfreq[i] != 0; if (!any) { c->dfreq[0] = 1; c->dfreq[1] = 1; } }
    build_lens(c->dfreq, 30, 15, dl);
    int nlen = 286, ndist = 30;
    while (nlen > 257 && !ll[nlen - 1]) nlen--;
    while (ndist > 1 && !dl[ndist - 1]) ndist--;
    for (i = 0; i < (uint32_t)nlen; i++) tmp[i] = ll[i];
    for (i = 0; i < (uint32_t)ndist; i++) tmp[nlen + i] = dl[i];
    int nt = rle_lens(tmp, nlen + ndist, ts, te);
    for (int k = 0; k < nt; k++) clf[ts[k]]++;
    build_lens(clf, 19, 7, cl);
    gen_codes(cl, 19, clcod);
    int ncl = 19;
    while (ncl > 4 && !cl[clorder[ncl - 1]]) ncl--;

    // cost in bits of each way of writing the block
    uint32_t dyn = 3 + 14 + 3 * ncl, fix = 3, k;
    for (k = 0; k < (uint32_t)nt; k++) dyn += cl[ts[k]] + (ts[k] == 16 ? 2 : ts[k] == 17 ? 3 : ts[k] == 18 ? 7 : 0);
    for (i = 0; i < 286; i++) {
        uint32_t e = i >= 257 ? lext_[i - 257] : 0;
        dyn += c->lfreq[i] * (ll[i] + e);
        fix += c->lfreq[i] * (flen[i] + e);
    }
    for (i = 0; i < 30; i++) {
        dyn += c->dfreq[i] * (dl[i] + dext_[i]);
        fix += c->dfreq[i] * (5 + dext_[i]);
    }
    uint32_t blocks = len / 65535 + 1;
    uint32_t sto = 8 * (len + 5 * blocks) + 7;

    if (sto <= dyn && sto <= fix) write_stored(c, last, start, len);
    else if (fix <= dyn) {
        putbits(c, last, 1); putbits(c, 1, 2);
        emit_syms(c, fcode, flen, fdcode, fdlen);
    } else {
        gen_codes(ll, 288, lcod); gen_codes(dl, 30, dcod);
        putbits(c, last, 1); putbits(c, 2, 2);
        putbits(c, nlen - 257, 5); putbits(c, ndist - 1, 5); putbits(c, ncl - 4, 4);
        for (i = 0; i < (uint32_t)ncl; i++) putbits(c, cl[clorder[i]], 3);
        for (k = 0; k < (uint32_t)nt; k++) {
            putbits(c, clcod[ts[k]], cl[ts[k]]);
            if (ts[k] == 16) putbits(c, te[k], 2); else if (ts[k] == 17) putbits(c, te[k], 3); else if (ts[k] == 18) putbits(c, te[k], 7);
        }
        emit_syms(c, lcod, ll, dcod, dl);
    }
    for (i = 0; i < 286; i++) c->lfreq[i] = 0;
    for (i = 0; i < 30; i++) c->dfreq[i] = 0;
    c->nsym = 0;
    c->blk_start = end;
}

static inline int emit_lit(dfl_t *c, unsigned ch) {
    c->lc[c->nsym] = (uint8_t)ch; c->dd[c->nsym++] = 0; c->lfreq[ch]++;
    return c->nsym == LITBUF - 1;
}
static inline int emit_match(dfl_t *c, uint32_t len, uint32_t dist) {
    c->lc[c->nsym] = (uint8_t)(len - 3); c->dd[c->nsym++] = (uint16_t)dist;
    c->lfreq[257 + lcode_tab[len - 3]]++; c->dfreq[dcode_of(dist)]++;
    return c->nsym == LITBUF - 1;
}

// ---- match finder ---------------------------------------------------------------------------
static inline uint32_t insert(dfl_t *c, uint32_t pos) {
    const uint8_t *p = c->src + pos;
    uint32_t h = (((uint32_t)p[0] << 10) ^ ((uint32_t)p[1] << 5) ^ p[2]) & (HSIZE - 1);
    uint32_t old = c->head[h], d = 0;
    c->head[h] = pos + 1;
    if (old && pos - (old - 1) <= MAXDIST) d = pos - (old - 1);
    c->prev[pos & WMASK] = (uint16_t)d;
    return old;                                                  // candidate + 1, or 0
}

static uint32_t longest(dfl_t *c, uint32_t pos, uint32_t cand, uint32_t best, uint32_t *start) {
    const uint8_t *s = c->src, *cur = s + pos;
    uint32_t maxl = c->n - pos, chain = c->chain, nice = c->nice;
    if (maxl > 258) maxl = 258;
    if (best >= maxl) return maxl;
    if (best >= c->good) chain >>= 2;
    if (nice > maxl) nice = maxl;
    for (;;) {
        const uint8_t *m = s + cand;
        if (m[best] == cur[best] && m[0] == cur[0] && m[1] == cur[1]) {
            uint32_t l = 2;
            while (l < maxl && m[l] == cur[l]) l++;
            if (l > best) { best = l; *start = cand; if (l >= nice) break; }
        }
        uint32_t d = c->prev[cand & WMASK];
        if (!d || --chain == 0 || d > cand) break;
        cand -= d;
        if (pos - cand > MAXDIST) break;
    }
    return best;
}

static void run(dfl_t *c, int fast) {
    const uint8_t *s = c->src;
    uint32_t n = c->n, pos = 0, mlen = 2, mstart = 0, p;
    int avail = 0, full;
    while (pos < n) {
        uint32_t hh = pos + 3 <= n ? insert(c, pos) : 0;
        if (fast) {
            uint32_t ml = 0, st = 0;
            if (hh && pos - (hh - 1) <= MAXDIST) ml = longest(c, pos, hh - 1, 2, &st);
            if (ml >= 3) {
                full = emit_match(c, ml, pos - st);
                if (ml <= c->lazy) for (p = pos + 1; p < pos + ml; p++) if (p + 3 <= n) insert(c, p);
                pos += ml;
            } else { full = emit_lit(c, s[pos]); pos++; }
            if (full) flush_block(c, pos, 0);
            continue;
        }
        uint32_t prevlen = mlen, prevstart = mstart;
        mlen = 2;
        if (hh && prevlen < c->lazy && pos - (hh - 1) <= MAXDIST) {
            uint32_t st = mstart;
            mlen = longest(c, pos, hh - 1, prevlen, &st);
            mstart = st;
            if (mlen == 3 && pos - mstart > 4096) mlen = 2;       // a 3-byte match that far away costs more than it saves
        }
        if (prevlen >= 3 && mlen <= prevlen) {
            uint32_t endp = pos - 1 + prevlen;
            full = emit_match(c, prevlen, pos - 1 - prevstart);
            for (p = pos + 1; p < endp; p++) if (p + 3 <= n) insert(c, p);
            avail = 0; mlen = 2; pos = endp;
            if (full) flush_block(c, pos, 0);
        } else if (avail) {
            full = emit_lit(c, s[pos - 1]);
            if (full) flush_block(c, pos, 0);
            pos++;
        } else { avail = 1; pos++; }
    }
    if (avail) emit_lit(c, s[n - 1]);
    flush_block(c, n, 1);
}

// wrap = 1: fluxo gzip completo (cabecalho + trailer); wrap = 0: deflate cru (o zip guarda o CRC por fora)
static int compress_common(const uint8_t *src, uint32_t n, int level, const char *name, int wrap,
                           inf_sink_fn sink, void *ud, uint32_t *outlen) {
    if (level < 0) level = 6;
    if (level > 9) level = 9;
    if (!tabs_ready) init_tabs();
    dfl_t *c = (dfl_t *)kmalloc(sizeof(dfl_t));
    if (!c) return INF_ENOMEM;
    uint32_t i;
    c->src = src; c->n = n; c->sink = sink; c->ud = ud; c->err = 0;
    c->bb = 0; c->bn = 0; c->outn = 0; c->outtotal = 0; c->blk_start = 0; c->nsym = 0;
    for (i = 0; i < 286; i++) c->lfreq[i] = 0;
    for (i = 0; i < 30; i++) c->dfreq[i] = 0;
    c->good = cfgt[level].good; c->lazy = cfgt[level].lazy; c->nice = cfgt[level].nice; c->chain = cfgt[level].chain;

    if (wrap) {
        putbyte(c, 0x1F); putbyte(c, 0x8B); putbyte(c, 8);
        putbyte(c, name && *name ? 8 : 0);
        putbyte(c, 0); putbyte(c, 0); putbyte(c, 0); putbyte(c, 0);
        putbyte(c, level == 9 ? 2 : level == 1 ? 4 : 0);
        putbyte(c, 255);
        if (name && *name) { while (*name) putbyte(c, (uint8_t)*name++); putbyte(c, 0); }
    }

    if (level == 0) write_stored(c, 1, 0, n);
    else {
        for (i = 0; i < HSIZE; i++) c->head[i] = 0;
        run(c, level <= 3);
    }
    align8(c);
    if (wrap) {
        uint32_t crc = crc32_update(0, src, n);
        for (i = 0; i < 4; i++) putbyte(c, (crc >> (8 * i)) & 255);
        for (i = 0; i < 4; i++) putbyte(c, (n >> (8 * i)) & 255);
    }
    flushout(c);
    int r = c->err;
    if (outlen) *outlen = c->outtotal;
    kfree(c);
    return r;
}

int gzip_compress(const uint8_t *src, uint32_t n, int level, const char *name, inf_sink_fn sink, void *ud, uint32_t *outlen) {
    return compress_common(src, n, level, name, 1, sink, ud, outlen);
}

int deflate_raw(const uint8_t *src, uint32_t n, int level, inf_sink_fn sink, void *ud, uint32_t *outlen) {
    return compress_common(src, n, level, 0, 0, sink, ud, outlen);
}
