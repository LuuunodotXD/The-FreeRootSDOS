#include "tls.h"
#include "net.h"
#include "idt.h"
#include "terminal.h"
#include "p256.h"
#include <stdint.h>

// 1 = imprime uma linha quando algo dá errado (ajuda muito na hora de depurar)
#define TLS_DEBUG 1

#define CS_ECDHE_RSA_AES128_GCM    0xC02F
#define CS_ECDHE_ECDSA_AES128_GCM  0xC02B

#define GROUP_SECP256R1  0x0017
#define GROUP_X25519     0x001d

#define REC_CCS        20
#define REC_ALERT      21
#define REC_HANDSHAKE  22
#define REC_APPDATA    23

#define HS_CLIENT_HELLO   1
#define HS_SERVER_HELLO   2
#define HS_CERTIFICATE    11
#define HS_SERVER_KEYEX   12
#define HS_CERT_REQUEST   13
#define HS_SERVER_DONE    14
#define HS_CLIENT_KEYEX   16
#define HS_FINISHED       20

#define MAX_FRAG      2048                 // tamanho máximo dos registros que a gente envia
#define REC_BUF_SIZE  (16384 + 256)        // maior registro que aceitamos receber (o GCM usa 16384 + 24)
#define HS_MSG_MAX    1024                 // maior mensagem de handshake que guardamos inteira

// Buffers estáticos: só existe uma conexão TLS por vez.
// A cadeia de certificados (a mensagem grande do handshake) não é guardada:
// ela passa pelo hash e é descartada, então não precisa de buffer pra ela.
static uint8_t  rec_buf[REC_BUF_SIZE];
static uint8_t  wrec_buf[5 + 8 + MAX_FRAG + 16];
static uint8_t  hs_msg[HS_MSG_MAX];
static const uint8_t *hs_pl;                // registro de handshake em andamento
static uint32_t hs_pl_len, hs_pl_off;
static Sha256   hs_hash;

// ---------------------------------------------------------------------
//  Utilidades
// ---------------------------------------------------------------------

// Ligado so durante o tls_close: la, qualquer falha ao enviar e esperada e nao
// deve virar mensagem de erro na tela.
static int g_silent = 0;

static int fail(TlsConn *t, const char *msg) {
    if (g_silent) return -1;
    t->err = msg;
#if TLS_DEBUG
    terminal_writestring("[tls] ");
    terminal_writestring(msg);
    terminal_putchar('\n');
#endif
    return -1;
}

static void put_seq(uint8_t out[8], uint32_t seq) {
    out[0] = out[1] = out[2] = out[3] = 0;
    out[4] = (uint8_t)(seq >> 24); out[5] = (uint8_t)(seq >> 16);
    out[6] = (uint8_t)(seq >> 8);  out[7] = (uint8_t)seq;
}

// Lê exatamente n bytes do TCP.
//  0 = ok, -1 = estourou o tempo, -2 = o servidor fechou a conexão
static int read_exact(TlsConn *t, uint8_t *dst, uint32_t n, uint32_t timeout_ms) {
    uint32_t got = 0;
    uint32_t t0  = timer_get_ticks();
    while (got < n) {
        uint32_t elapsed = timer_get_ticks() - t0;
        if (elapsed >= timeout_ms) return -1;
        uint32_t want = n - got;
        if (want > 0xFFFF) want = 0xFFFF;
        int r = tcp_recv(t->tcp, dst + got, (uint16_t)want, timeout_ms - elapsed);
        if (r > 0)       got += (uint32_t)r;
        else if (r == 0) return -2;
        else             return -1;
    }
    return 0;
}

// Manda tudo pelo TCP, quebrando em pedaços que cabem num segmento
static int send_all(TlsConn *t, const uint8_t *d, uint32_t n) {
    while (n) {
        uint16_t k = (uint16_t)(n > 1400 ? 1400 : n);
        int r = tcp_send(t->tcp, d, k);
        if (r < 0) return fail(t, "nao consegui enviar os dados pelo TCP");
        d += k; n -= k;
        net_poll();   // dá chance de processar ACKs entre os segmentos
    }
    return 0;
}

// ---------------------------------------------------------------------
//  Camada de registros
// ---------------------------------------------------------------------

static int send_record(TlsConn *t, uint8_t type, const uint8_t *data, uint32_t len) {
    if (len > MAX_FRAG) return fail(t, "registro grande demais para enviar");

    if (!t->enc_wr) {
        wrec_buf[0] = type; wrec_buf[1] = 3; wrec_buf[2] = 3;
        wrec_buf[3] = (uint8_t)(len >> 8); wrec_buf[4] = (uint8_t)len;
        for (uint32_t i = 0; i < len; i++) wrec_buf[5 + i] = data[i];
        return send_all(t, wrec_buf, 5 + len);
    }

    uint8_t seq[8], iv[12], aad[13], tag[16];
    put_seq(seq, t->wr_seq);
    for (int i = 0; i < 4; i++) iv[i] = t->wr_iv[i];
    for (int i = 0; i < 8; i++) iv[4 + i] = seq[i];
    for (int i = 0; i < 8; i++) aad[i] = seq[i];
    aad[8] = type; aad[9] = 3; aad[10] = 3;
    aad[11] = (uint8_t)(len >> 8); aad[12] = (uint8_t)len;

    aesgcm_encrypt(&t->wr, iv, aad, 13, data, len, wrec_buf + 13, tag);
    for (int i = 0; i < 8; i++)  wrec_buf[5 + i]       = seq[i];     // nonce explícito
    for (int i = 0; i < 16; i++) wrec_buf[13 + len + i] = tag[i];
    uint32_t total = 8 + len + 16;
    wrec_buf[0] = type; wrec_buf[1] = 3; wrec_buf[2] = 3;
    wrec_buf[3] = (uint8_t)(total >> 8); wrec_buf[4] = (uint8_t)total;
    t->wr_seq++;
    return send_all(t, wrec_buf, 5 + total);
}

// Lê um registro inteiro (e decifra, se já estivermos criptografados).
//  0 = ok, -1 = tempo esgotado sem consumir nada, -2 = servidor fechou, -3 = erro fatal
static int read_record(TlsConn *t, uint8_t *type, uint8_t **pl, uint32_t *plen,
                       uint32_t timeout_ms) {
    uint8_t hdr[5];
    int r = read_exact(t, hdr, 1, timeout_ms);
    if (r < 0) return r;
    // Depois do primeiro byte já estamos no meio de um registro: se travar
    // agora a gente perde o sincronismo do fluxo, então damos mais folga.
    r = read_exact(t, hdr + 1, 4, 15000);
    if (r < 0) { fail(t, "a conexao travou no meio de um registro"); return -3; }

    uint32_t len = ((uint32_t)hdr[3] << 8) | hdr[4];
    if (len > REC_BUF_SIZE) { fail(t, "o servidor mandou um registro grande demais"); return -3; }
    r = read_exact(t, rec_buf, len, 15000);
    if (r < 0) { fail(t, "a conexao travou no meio de um registro"); return -3; }

    *type = hdr[0];

    if (!t->enc_rd) {
        *pl = rec_buf; *plen = len;
        return 0;
    }

    if (len < 24) { fail(t, "registro criptografado curto demais"); return -3; }
    uint8_t seq[8], iv[12], aad[13];
    put_seq(seq, t->rd_seq);
    for (int i = 0; i < 4; i++) iv[i] = t->rd_iv[i];
    for (int i = 0; i < 8; i++) iv[4 + i] = rec_buf[i];
    for (int i = 0; i < 8; i++) aad[i] = seq[i];
    uint32_t dlen = len - 24;
    aad[8] = hdr[0]; aad[9] = 3; aad[10] = 3;
    aad[11] = (uint8_t)(dlen >> 8); aad[12] = (uint8_t)dlen;

    if (aesgcm_decrypt(&t->rd, iv, aad, 13, rec_buf + 8, dlen, rec_buf + 8, rec_buf + len - 16) != 0) {
        fail(t, "o registro falhou na verificacao de integridade");
        return -3;
    }
    t->rd_seq++;
    *pl = rec_buf + 8; *plen = dlen;
    return 0;
}

// ---------------------------------------------------------------------
//  Handshake: leitura de mensagens (podem vir fatiadas ou agrupadas)
// ---------------------------------------------------------------------

static char alert_msg[] = "o servidor mandou um alerta (nivel=0 codigo=000)";

static void alert_fmt(uint8_t level, uint8_t code) {
    // acha os dois '=' da mensagem e preenche os números logo depois
    int eq = 0;
    for (int i = 0; alert_msg[i]; i++) {
        if (alert_msg[i] != '=') continue;
        if (eq == 0) {
            alert_msg[i + 1] = (char)('0' + (level % 10));
        } else {
            alert_msg[i + 1] = (char)('0' + code / 100);
            alert_msg[i + 2] = (char)('0' + (code / 10) % 10);
            alert_msg[i + 3] = (char)('0' + code % 10);
        }
        eq++;
    }
}

// Pega n bytes do fluxo de handshake (dst = 0 só descarta), lendo registros
// novos apenas quando precisa. Tudo que passa por aqui entra no hash.
static int hs_get(TlsConn *t, uint8_t *dst, uint32_t n, uint32_t timeout_ms) {
    while (n) {
        if (hs_pl_off >= hs_pl_len) {
            uint8_t rtype; uint8_t *pl; uint32_t plen;
            int r = read_record(t, &rtype, &pl, &plen, timeout_ms);
            if (r == -1) return fail(t, "tempo esgotado esperando o servidor");
            if (r == -2) return fail(t, "o servidor desconectou durante o handshake");
            if (r < 0)   return -1;
            if (rtype == REC_ALERT) {
                if (plen >= 2) alert_fmt(pl[0], pl[1]);
                return fail(t, alert_msg);
            }
            if (rtype != REC_HANDSHAKE) return fail(t, "chegou algo inesperado durante o handshake");
            hs_pl = pl; hs_pl_len = plen; hs_pl_off = 0;
            continue;
        }
        uint32_t k = hs_pl_len - hs_pl_off;
        if (k > n) k = n;
        sha256_update(&hs_hash, hs_pl + hs_pl_off, k);
        if (dst) {
            for (uint32_t i = 0; i < k; i++) dst[i] = hs_pl[hs_pl_off + i];
            dst += k;
        }
        hs_pl_off += k; n -= k;
    }
    return 0;
}

// Lê a próxima mensagem de handshake. body aponta pra hs_msg e só tem os
// primeiros HS_MSG_MAX bytes; *blen é o tamanho real da mensagem. O que passar
// disso (ex.: a cadeia de certificados) é descartado.
static int hs_next(TlsConn *t, uint8_t *type, const uint8_t **body, uint32_t *blen,
                   uint32_t timeout_ms) {
    uint8_t hdr[4];
    if (hs_get(t, hdr, 4, timeout_ms) < 0) return -1;
    uint32_t ml   = ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
    uint32_t keep = ml > HS_MSG_MAX ? HS_MSG_MAX : ml;
    if (hs_get(t, hs_msg, keep, timeout_ms) < 0) return -1;
    if (ml > keep && hs_get(t, 0, ml - keep, timeout_ms) < 0) return -1;
    *type = hdr[0]; *body = hs_msg; *blen = ml;
    return 0;
}

// ---------------------------------------------------------------------
//  PRF do TLS 1.2 (P_SHA256)
// ---------------------------------------------------------------------

static void tls_prf(const uint8_t *secret, uint32_t slen, const char *label,
                    const uint8_t *seed, uint32_t seedlen,
                    uint8_t *out, uint32_t outlen) {
    uint8_t ls[96];
    uint32_t total = 0;
    while (label[total]) { ls[total] = (uint8_t)label[total]; total++; }
    for (uint32_t i = 0; i < seedlen; i++) ls[total + i] = seed[i];
    total += seedlen;

    uint8_t a[32], tmp[32], blk[32];
    hmac_sha256(secret, slen, ls, total, 0, 0, a);          // A(1)
    while (outlen) {
        hmac_sha256(secret, slen, a, 32, ls, total, blk);
        uint32_t n = outlen > 32 ? 32 : outlen;
        for (uint32_t i = 0; i < n; i++) out[i] = blk[i];
        out += n; outlen -= n;
        if (outlen) {
            hmac_sha256(secret, slen, a, 32, 0, 0, tmp);    // A(i+1)
            for (int i = 0; i < 32; i++) a[i] = tmp[i];
        }
    }
}

// ---------------------------------------------------------------------
//  ClientHello
// ---------------------------------------------------------------------

static int build_client_hello(const uint8_t random[32], const char *host, uint8_t *o) {
    int hostlen = 0;
    while (host[hostlen]) hostlen++;
    if (hostlen > 200) return -1;

    int p = 4;                                  // o cabeçalho do handshake entra no final
    o[p++] = 3; o[p++] = 3;                     // client_version = TLS 1.2
    for (int i = 0; i < 32; i++) o[p++] = random[i];
    o[p++] = 0;                                 // session id vazio
    o[p++] = 0; o[p++] = 4;                     // 2 cipher suites
    o[p++] = CS_ECDHE_RSA_AES128_GCM >> 8;   o[p++] = CS_ECDHE_RSA_AES128_GCM & 0xFF;
    o[p++] = CS_ECDHE_ECDSA_AES128_GCM >> 8; o[p++] = CS_ECDHE_ECDSA_AES128_GCM & 0xFF;
    o[p++] = 1; o[p++] = 0;                     // compressão: nenhuma

    int ext_len_pos = p; p += 2;
    int ext_start = p;

    // server_name (SNI)
    o[p++] = 0x00; o[p++] = 0x00;
    int sni_len = 2 + 1 + 2 + hostlen;
    o[p++] = (uint8_t)(sni_len >> 8); o[p++] = (uint8_t)sni_len;
    o[p++] = (uint8_t)((sni_len - 2) >> 8); o[p++] = (uint8_t)(sni_len - 2);
    o[p++] = 0;                                 // host_name
    o[p++] = (uint8_t)(hostlen >> 8); o[p++] = (uint8_t)hostlen;
    for (int i = 0; i < hostlen; i++) o[p++] = (uint8_t)host[i];

    // supported_groups: x25519 primeiro (é mais rápida) e secp256r1 de reserva.
    // Servidores OpenSSL com certificado ECDSA P-256 também exigem que essa
    // curva esteja na lista do cliente, senão recusam o handshake.
    o[p++] = 0x00; o[p++] = 0x0a; o[p++] = 0x00; o[p++] = 0x06;
    o[p++] = 0x00; o[p++] = 0x04; o[p++] = 0x00; o[p++] = 0x1d;
    o[p++] = 0x00; o[p++] = 0x17;

    // ec_point_formats: uncompressed
    o[p++] = 0x00; o[p++] = 0x0b; o[p++] = 0x00; o[p++] = 0x02;
    o[p++] = 0x01; o[p++] = 0x00;

    // signature_algorithms
    o[p++] = 0x00; o[p++] = 0x0d; o[p++] = 0x00; o[p++] = 0x08;
    o[p++] = 0x00; o[p++] = 0x06;
    o[p++] = 0x04; o[p++] = 0x01;               // rsa_pkcs1_sha256
    o[p++] = 0x08; o[p++] = 0x04;               // rsa_pss_rsae_sha256
    o[p++] = 0x04; o[p++] = 0x03;               // ecdsa_secp256r1_sha256

    // renegotiation_info (vazio) — alguns servidores mais chatos gostam de ver
    o[p++] = 0xff; o[p++] = 0x01; o[p++] = 0x00; o[p++] = 0x01; o[p++] = 0x00;

    int ext_len = p - ext_start;
    o[ext_len_pos] = (uint8_t)(ext_len >> 8);
    o[ext_len_pos + 1] = (uint8_t)ext_len;

    int body = p - 4;
    o[0] = HS_CLIENT_HELLO;
    o[1] = (uint8_t)(body >> 16); o[2] = (uint8_t)(body >> 8); o[3] = (uint8_t)body;
    return p;
}

// ---------------------------------------------------------------------
//  API pública
// ---------------------------------------------------------------------

int tls_connect(TlsConn *t, TcpConn *tcp, const char *hostname, uint32_t timeout_ms) {
    t->tcp = tcp; t->up = 0; t->closed = 0; t->err = 0;
    t->enc_wr = t->enc_rd = 0;
    t->wr_seq = t->rd_seq = 0;
    t->app_pos = t->app_len = 0;
    t->app_ptr = 0;
    hs_pl_len = hs_pl_off = 0;
    sha256_init(&hs_hash);

    if (tcp->state != TCP_STATE_ESTABLISHED) { fail(t, "a conexao TCP ainda nao foi estabelecida"); return 0; }

    uint8_t client_random[32], server_random[32];
    uint8_t priv[32], pub[32];            // X25519
    uint8_t priv_p[32], pub_p[65];        // P-256 (só gerado se o servidor escolher essa curva)
    uint8_t server_pub[65];
    int group = 0;
    crypto_random_add(timer_get_ticks());   // mais um pouco de jitter antes de sortear
    crypto_random(client_random, 32);
    crypto_random(priv, 32);
    x25519_base(pub, priv);

    // 1) ClientHello
    static uint8_t hello[512];
    int hl = build_client_hello(client_random, hostname, hello);
    if (hl < 0) { fail(t, "o nome do host e longo demais"); return 0; }
    sha256_update(&hs_hash, hello, (uint32_t)hl);
    if (send_record(t, REC_HANDSHAKE, hello, (uint32_t)hl) < 0) return 0;

    // 2) ServerHello .. ServerHelloDone
    int got_hello = 0, got_keyex = 0;
    for (;;) {
        uint8_t type; const uint8_t *body; uint32_t blen;
        if (hs_next(t, &type, &body, &blen, timeout_ms) < 0) return 0;

        if ((type == HS_SERVER_HELLO || type == HS_SERVER_KEYEX) && blen > HS_MSG_MAX) {
            fail(t, "uma mensagem do handshake e maior do que cabe aqui"); return 0;
        }

        if (type == HS_SERVER_HELLO) {
            if (blen < 38 || body[0] != 3 || body[1] != 3) {
                fail(t, "o servidor nao fala TLS 1.2"); return 0;
            }
            for (int i = 0; i < 32; i++) server_random[i] = body[2 + i];
            uint32_t sid = body[34];
            if (35 + sid + 3 > blen) { fail(t, "o server hello parece cortado"); return 0; }
            uint16_t cs = (uint16_t)((body[35 + sid] << 8) | body[36 + sid]);
            if (cs != CS_ECDHE_RSA_AES128_GCM && cs != CS_ECDHE_ECDSA_AES128_GCM) {
                fail(t, "o servidor escolheu uma cipher suite que nao suportamos"); return 0;
            }
            if (body[37 + sid] != 0) { fail(t, "o servidor quer compressao, que nao suportamos"); return 0; }
            got_hello = 1;
        }
        else if (type == HS_CERTIFICATE) {
            // Só passa pelo hash. Não validamos o certificado (veja tls.h).
        }
        else if (type == HS_SERVER_KEYEX) {
            if (blen < 4 || body[0] != 3) {
                fail(t, "a troca de chaves do servidor nao usa curva nomeada"); return 0;
            }
            uint16_t g = (uint16_t)((body[1] << 8) | body[2]);
            if (g == GROUP_X25519 && body[3] == 32 && blen >= 36) {
                for (int i = 0; i < 32; i++) server_pub[i] = body[4 + i];
            } else if (g == GROUP_SECP256R1 && body[3] == 65 && blen >= 69 && body[4] == 0x04) {
                for (int i = 0; i < 65; i++) server_pub[i] = body[4 + i];
            } else {
                fail(t, "o servidor escolheu uma curva que nao suportamos (so x25519 ou P-256)"); return 0;
            }
            group = g;
            got_keyex = 1;
        }
        else if (type == HS_CERT_REQUEST) {
            fail(t, "o servidor exige certificado do cliente, e isso nao suportamos"); return 0;
        }
        else if (type == HS_SERVER_DONE) {
            break;
        }
        // outros tipos (ex.: CertificateStatus) a gente só ignora
    }
    if (!got_hello || !got_keyex) { fail(t, "o servidor pulou uma etapa obrigatoria do handshake"); return 0; }

    // 3) Segredo compartilhado e chaves
    uint8_t shared[32], ms[48], seed[64], kb[40];
    if (group == GROUP_X25519) {
        x25519(shared, priv, server_pub);
    } else {
        if (p256_keygen(priv_p, pub_p) != 0) { fail(t, "nao consegui gerar a chave P-256"); return 0; }
        if (p256_ecdh(shared, priv_p, server_pub) != 0) {
            fail(t, "o servidor mandou um ponto P-256 que nao esta na curva"); return 0;
        }
    }

    for (int i = 0; i < 32; i++) { seed[i] = client_random[i]; seed[32 + i] = server_random[i]; }
    tls_prf(shared, 32, "master secret", seed, 64, ms, 48);

    for (int i = 0; i < 32; i++) { seed[i] = server_random[i]; seed[32 + i] = client_random[i]; }
    tls_prf(ms, 48, "key expansion", seed, 64, kb, 40);

    aesgcm_init(&t->wr, kb);          // client_write_key
    aesgcm_init(&t->rd, kb + 16);     // server_write_key
    for (int i = 0; i < 4; i++) { t->wr_iv[i] = kb[32 + i]; t->rd_iv[i] = kb[36 + i]; }

    for (int i = 0; i < 32; i++) { shared[i] = 0; priv[i] = 0; priv_p[i] = 0; }   // não precisamos mais

    // 4) ClientKeyExchange
    uint8_t cke[4 + 1 + 65];
    uint32_t publen = (group == GROUP_X25519) ? 32 : 65;
    const uint8_t *mypub = (group == GROUP_X25519) ? pub : pub_p;
    cke[0] = HS_CLIENT_KEYEX; cke[1] = 0; cke[2] = 0; cke[3] = (uint8_t)(1 + publen);
    cke[4] = (uint8_t)publen;
    for (uint32_t i = 0; i < publen; i++) cke[5 + i] = mypub[i];
    sha256_update(&hs_hash, cke, 5 + publen);
    if (send_record(t, REC_HANDSHAKE, cke, 5 + publen) < 0) return 0;

    // 5) ChangeCipherSpec — daqui pra frente o que a gente manda vai cifrado
    uint8_t ccs = 1;
    if (send_record(t, REC_CCS, &ccs, 1) < 0) return 0;
    t->enc_wr = 1;
    t->wr_seq = 0;

    // 6) Finished do cliente
    uint8_t hh[32], fin[16], expected[12];
    Sha256 tmp = hs_hash;
    sha256_final(&tmp, hh);
    fin[0] = HS_FINISHED; fin[1] = 0; fin[2] = 0; fin[3] = 12;
    tls_prf(ms, 48, "client finished", hh, 32, fin + 4, 12);
    sha256_update(&hs_hash, fin, 16);
    if (send_record(t, REC_HANDSHAKE, fin, 16) < 0) return 0;

    // 7) ChangeCipherSpec do servidor
    {
        uint8_t rtype; uint8_t *pl; uint32_t plen;
        for (;;) {
            int r = read_record(t, &rtype, &pl, &plen, timeout_ms);
            if (r == -1) { fail(t, "tempo esgotado esperando o final do handshake do servidor"); return 0; }
            if (r == -2) { fail(t, "o servidor desconectou antes de terminar"); return 0; }
            if (r < 0) return 0;
            if (rtype == REC_ALERT) {
                if (plen >= 2) alert_fmt(pl[0], pl[1]);
                fail(t, alert_msg); return 0;
            }
            if (rtype == REC_CCS) break;
            if (rtype == REC_HANDSHAKE) {          // ex.: NewSessionTicket: também conta no hash
                sha256_update(&hs_hash, pl, plen);
                continue;
            }
            fail(t, "esperava o change-cipher-spec do servidor"); return 0;
        }
        t->enc_rd = 1;
        t->rd_seq = 0;
    }

    // O Finished do servidor cobre o handshake inteiro, inclusive o nosso Finished
    tmp = hs_hash;
    sha256_final(&tmp, hh);
    tls_prf(ms, 48, "server finished", hh, 32, expected, 12);
    for (int i = 0; i < 48; i++) ms[i] = 0;

    // 8) Finished do servidor (já vem cifrado e num registro novo)
    hs_pl_len = hs_pl_off = 0;
    {
        uint8_t type; const uint8_t *body; uint32_t blen;
        if (hs_next(t, &type, &body, &blen, timeout_ms) < 0) return 0;
        if (type != HS_FINISHED || blen != 12) { fail(t, "a mensagem finished do servidor esta malformada"); return 0; }
        uint8_t diff = 0;
        for (int i = 0; i < 12; i++) diff |= (uint8_t)(body[i] ^ expected[i]);
        if (diff) { fail(t, "o finished do servidor nao confere, handshake com problema"); return 0; }
    }

    t->up = 1;
    return 1;
}

int tls_send(TlsConn *t, const uint8_t *data, uint32_t len) {
    if (!t->up || t->closed) return -1;
    uint32_t sent = 0;
    while (sent < len) {
        uint32_t n = len - sent;
        if (n > MAX_FRAG) n = MAX_FRAG;
        if (send_record(t, REC_APPDATA, data + sent, n) < 0) return -1;
        sent += n;
    }
    return (int)sent;
}

int tls_recv(TlsConn *t, uint8_t *buf, uint16_t maxlen, uint32_t timeout_ms) {
    if (!t->up) return -1;

    while (t->app_pos >= t->app_len) {
        if (t->closed) return 0;

        uint8_t type; uint8_t *pl; uint32_t plen;
        int r = read_record(t, &type, &pl, &plen, timeout_ms);
        if (r == -1) return -1;                        // só timeout, dá pra tentar de novo
        if (r == -2) { t->closed = 1; return 0; }      // servidor fechou o TCP
        if (r < 0)   { t->closed = 1; return -1; }     // erro fatal (t->err explica)

        if (type == REC_ALERT) { t->closed = 1; return 0; }   // close_notify ou algo pior
        if (type != REC_APPDATA) continue;                      // ignora o resto
        // Os dados ficam onde foram decifrados (rec_buf): nada de segunda cópia.
        // O próximo registro só é lido depois que este for consumido por inteiro.
        t->app_ptr = pl;
        t->app_pos = 0;
        t->app_len = plen;
    }

    uint32_t n = t->app_len - t->app_pos;
    if (n > maxlen) n = maxlen;
    for (uint32_t i = 0; i < n; i++) buf[i] = t->app_ptr[t->app_pos + i];
    t->app_pos += n;
    return (int)n;
}

void tls_close(TlsConn *t) {
    // O close_notify e so uma despedida educada. Se o servidor ja encerrou o lado
    // dele (TCP em CLOSE_WAIT ou fechado), nao tem mais por onde mandar e isso nao
    // e erro nenhum, entao so manda quando a conexao ainda esta de pe.
    if (t->up && !t->closed && t->tcp->state == TCP_STATE_ESTABLISHED) {
        uint8_t alert[2] = { 1, 0 };   // warning / close_notify
        g_silent = 1;
        send_record(t, REC_ALERT, alert, 2);
        g_silent = 0;
    }
    t->up = 0;
    t->closed = 1;
    tcp_close(t->tcp);
}
