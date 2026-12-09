#ifndef TCP_H
#define TCP_H
#include <stdint.h>

#define TCP_STATE_CLOSED      0
#define TCP_STATE_SYN_SENT    1
#define TCP_STATE_ESTABLISHED 2
#define TCP_STATE_FIN_WAIT_1  3
#define TCP_STATE_FIN_WAIT_2  4
#define TCP_STATE_CLOSE_WAIT  5
#define TCP_STATE_LAST_ACK    6

// Buffer de recepção = janela anunciada ao servidor. O buffer é circular, então
// o tamanho PRECISA ser potência de 2. 16 KB rende uns 160 KB/s com 100 ms de
// ping, de sobra pra um sistema com 4 MiB de RAM. Máximo: 32768 (a janela tem
// 16 bits e a gente não usa window scaling).
#define TCP_RX_BUF  8192
_Static_assert((TCP_RX_BUF & (TCP_RX_BUF - 1)) == 0, "TCP_RX_BUF must be a power of two");
_Static_assert(TCP_RX_BUF <= 32768, "TCP_RX_BUF can't go above 32768 without window scaling");

typedef struct {
    uint8_t  remote_ip[4];
    uint16_t remote_port;
    uint16_t local_port;
    uint32_t snd_seq;       // próximo seq a enviar
    uint32_t snd_una;       // primeiro seq que o remoto ainda não confirmou
    uint32_t rcv_ack;       // próximo seq esperado do remoto
    int      state;
    int      remote_fin;    // recebeu FIN do remoto

    uint8_t  rx_buf[TCP_RX_BUF];
    uint32_t rx_len;        // bytes disponíveis pra ler
    uint32_t rx_head;       // posição do próximo byte a ler (buffer circular)
    uint32_t adv_win;       // última janela que anunciamos ao servidor
} TcpConn;

// Conecta. Retorna 1 se OK, 0 se timeout/falha.
int  tcp_connect(TcpConn *conn, const uint8_t ip[4],
                 uint16_t port, uint32_t timeout_ms);

// Envia dados. Retorna bytes enviados ou -1.
int  tcp_send(TcpConn *conn, const uint8_t *data, uint16_t len);

// Recebe dados disponíveis. Retorna bytes, 0 se fechado, -1 se timeout.
int  tcp_recv(TcpConn *conn, uint8_t *buf, uint16_t maxlen,
              uint32_t timeout_ms);

// Fecha a conexão.
void tcp_close(TcpConn *conn);

// Chamado pelo ip_handle para cada segmento TCP.
void tcp_handle(const uint8_t *src_ip, const uint8_t *data, uint16_t len);

#endif
