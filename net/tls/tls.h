#ifndef TLS_H
#define TLS_H
#include <stdint.h>
#include "tcp.h"
#include "crypto.h"

// TLS 1.2 básico: ECDHE (X25519) + AES-128-GCM, cipher suites
//   TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256   (0xC02F)
//   TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 (0xC02B)
//
// IMPORTANTE: o certificado do servidor NÃO é validado. O tráfego vai
// criptografado, mas qualquer um no meio do caminho consegue se passar pelo
// servidor. Serve pra abrir sites, não pra proteger nada sensível.
//
// Só uma conexão TLS por vez (os buffers de handshake são estáticos).

typedef struct {
    TcpConn    *tcp;
    int         up;          // handshake concluído
    int         closed;      // servidor fechou (alert ou FIN)
    const char *err;         // última mensagem de erro (ou 0)

    AesGcm      wr, rd;
    uint8_t     wr_iv[4], rd_iv[4];
    uint32_t    wr_seq, rd_seq;
    int         enc_wr, enc_rd;

    const uint8_t *app_ptr;         // dados decifrados ainda não lidos (apontam pro buffer interno)
    uint32_t    app_pos, app_len;
} TlsConn;

// Faz o handshake em cima de uma conexão TCP já estabelecida.
// hostname vai no SNI (necessário pra maioria dos sites). Retorna 1 se OK, 0 se falhou.
int  tls_connect(TlsConn *t, TcpConn *tcp, const char *hostname, uint32_t timeout_ms);

// Envia dados. Retorna quantidade de bytes enviados ou -1.
int  tls_send(TlsConn *t, const uint8_t *data, uint32_t len);

// Recebe dados. Retorna bytes lidos, 0 se o servidor fechou, -1 se estourou o timeout.
int  tls_recv(TlsConn *t, uint8_t *buf, uint16_t maxlen, uint32_t timeout_ms);

// Manda close_notify e fecha o TCP.
void tls_close(TlsConn *t);

#endif
