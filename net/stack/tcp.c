#include "tcp.h"
#include "ip.h"
#include "net.h"
#include "idt.h"
#include "crypto.h"
#include <stdint.h>

// 1 = imprime os segmentos recebidos no terminal (barulhento, só pra depurar)
#define TCP_DEBUG 0

// ---- Flags TCP ----
#define TF_FIN  0x01
#define TF_SYN  0x02
#define TF_RST  0x04
#define TF_PSH  0x08
#define TF_ACK  0x10

typedef struct {
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack_seq;
    uint8_t  data_off;    // bits 7:4 = header length em words de 32 bits
    uint8_t  flags;
    uint16_t window;
    uint16_t checksum;
    uint16_t urgent;
} __attribute__((packed)) TcpHdr;

// Retransmissao: espera o ACK por TCP_RTO_INIT ms e dobra a espera a cada
// tentativa perdida (500, 1000, 2000...). Depois de TCP_MAX_TRIES desiste.
#define TCP_RTO_INIT   500
#define TCP_MAX_TRIES  6

// Conexão ativa (uma de cada vez)
static TcpConn *g_conn = 0;

// Porta local dinâmica
static uint16_t next_port = 49152;

// ---- Checksum TCP (com pseudo-header) ----
static uint16_t tcp_cksum(const uint8_t src[4], const uint8_t dst[4],
                           const uint8_t *seg, uint16_t seglen) {
    uint32_t sum = 0;
    sum += ((uint32_t)src[0] << 8) | src[1];
    sum += ((uint32_t)src[2] << 8) | src[3];
    sum += ((uint32_t)dst[0] << 8) | dst[1];
    sum += ((uint32_t)dst[2] << 8) | dst[3];
    sum += 0x0006;          // protocolo TCP
    sum += seglen;
    for (int i = 0; i + 1 < seglen; i += 2)
        sum += ((uint32_t)seg[i] << 8) | seg[i+1];
    if (seglen & 1)
        sum += (uint32_t)seg[seglen-1] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)(~sum);
}

// ---- Envia segmento TCP ----
static int tcp_send_seg(TcpConn *conn, uint8_t flags,
                         const uint8_t *data, uint16_t dlen) {
    static uint8_t buf[20 + 1460];
    uint16_t seglen = (uint16_t)(20 + dlen);
    if (dlen > 1460) return -1;

    TcpHdr *hdr = (TcpHdr *)buf;
    hdr->src_port = htons(conn->local_port);
    hdr->dst_port = htons(conn->remote_port);
    hdr->seq      = htonl(conn->snd_seq);
    hdr->ack_seq  = (flags & TF_ACK) ? htonl(conn->rcv_ack) : 0;
    hdr->data_off = 0x50;           // 5 words de 32 bits = 20 bytes
    hdr->flags    = flags;
    conn->adv_win = TCP_RX_BUF - conn->rx_len;        // o que ainda cabe no buffer
    hdr->window   = htons((uint16_t)conn->adv_win);
    hdr->checksum = 0;
    hdr->urgent   = 0;

    for (int i = 0; i < dlen; i++) buf[20 + i] = data[i];

    hdr->checksum = htons(tcp_cksum(net_ip, conn->remote_ip, buf, seglen));
    return ip_send(conn->remote_ip, IP_PROTO_TCP, buf, seglen);
}

// Reenvia um segmento que ja tinha sido enviado antes, com o seq original.
// (tcp_send_seg sempre usa snd_seq, entao emprestamos o campo por um instante.)
static void tcp_resend_at(TcpConn *conn, uint32_t seq, uint8_t flags,
                          const uint8_t *data, uint16_t dlen) {
    uint32_t keep = conn->snd_seq;
    conn->snd_seq = seq;
    tcp_send_seg(conn, flags, data, dlen);
    conn->snd_seq = keep;
}

// 1 se a confirmacao (ack) ja cobre ate o seq 'upto'. Compara com wrap-around.
static int tcp_acked(const TcpConn *conn, uint32_t upto) {
    return (int32_t)(conn->snd_una - upto) >= 0;
}

// ---- API pública ----

int tcp_connect(TcpConn *conn, const uint8_t ip[4],
                uint16_t port, uint32_t timeout_ms) {
    for (int i = 0; i < 4; i++) conn->remote_ip[i] = ip[i];
    conn->remote_port = port;
    conn->local_port  = next_port++;
    conn->snd_seq     = timer_get_ticks() * 7919 + 1;
    conn->snd_una     = conn->snd_seq;
    conn->rcv_ack     = 0;
    conn->state       = TCP_STATE_CLOSED;
    conn->remote_fin  = 0;
    conn->rx_len      = 0;
    conn->rx_head     = 0;
    conn->adv_win     = 0;
    g_conn            = conn;

    // Envia o SYN e, se o SYN-ACK nao vier, manda de novo com espera crescente
    // (se o ARP ainda nao resolveu, o ip_send falha e cai na mesma rotina).
    conn->state = TCP_STATE_SYN_SENT;
    uint32_t iss = conn->snd_seq;
    conn->snd_seq = iss + 1;            // SYN consome 1 byte de seq
    uint32_t t0   = timer_get_ticks();
    uint32_t rto  = TCP_RTO_INIT;
    uint32_t next = 0;                  // instante (relativo a t0) do proximo envio
    while (timer_get_ticks() - t0 < timeout_ms) {
        uint32_t now = timer_get_ticks() - t0;
        if (now >= next) {
            tcp_resend_at(conn, iss, TF_SYN, 0, 0);
            next = now + rto;
            if (rto < 4000) rto *= 2;
        }
        net_poll();
        if (conn->state == TCP_STATE_ESTABLISHED) return 1;
        if (conn->state == TCP_STATE_CLOSED)      return 0;
    }
    conn->state = TCP_STATE_CLOSED;
    g_conn = 0;
    return 0;
}

int tcp_send(TcpConn *conn, const uint8_t *data, uint16_t len) {
    if (conn->state != TCP_STATE_ESTABLISHED) return -1;
    if (len == 0) return 0;

    // Stop-and-wait: manda o segmento e so volta quando o servidor confirmou.
    // Os dados continuam no buffer de quem chamou, entao nao precisa de copia
    // propria pra retransmitir (economiza RAM).
    uint32_t seq = conn->snd_seq;
    uint32_t end = seq + len;
    tcp_send_seg(conn, TF_PSH | TF_ACK, data, len);   // se falhar (ARP), a retransmissao cobre
    conn->snd_seq = end;

    uint32_t rto = TCP_RTO_INIT;
    for (int tries = 0; tries < TCP_MAX_TRIES; tries++) {
        uint32_t t0 = timer_get_ticks();
        while (timer_get_ticks() - t0 < rto) {
            net_poll();
            if (tcp_acked(conn, end)) return len;
            if (conn->state != TCP_STATE_ESTABLISHED &&
                conn->state != TCP_STATE_CLOSE_WAIT) return -1;
        }
        tcp_resend_at(conn, seq, TF_PSH | TF_ACK, data, len);
        rto *= 2;
    }
    return tcp_acked(conn, end) ? len : -1;   // servidor sumiu
}

// Só vale a pena avisar o servidor de que abriu espaço quando a janela era
// pequena demais pra ele mandar um segmento inteiro (ou cresceu bastante).
#define TCP_WIN_UPDATE_MIN  1460

int tcp_recv(TcpConn *conn, uint8_t *buf, uint16_t maxlen,
             uint32_t timeout_ms) {
    uint32_t t0 = timer_get_ticks();
    while (timer_get_ticks() - t0 < timeout_ms) {
        net_poll();
        if (conn->rx_len > 0) {
            uint32_t n = conn->rx_len > maxlen ? maxlen : conn->rx_len;
            uint32_t h = conn->rx_head;
            for (uint32_t i = 0; i < n; i++) {
                buf[i] = conn->rx_buf[h];
                h = (h + 1) & (TCP_RX_BUF - 1);
            }
            conn->rx_head = h;
            conn->rx_len -= n;

            // Se a gente tinha fechado (ou quase) a janela, o servidor está
            // parado esperando. Sem este ACK ele só volta quando sondar a janela
            // por conta própria, o que pode demorar vários segundos.
            uint32_t room = TCP_RX_BUF - conn->rx_len;
            if (conn->state == TCP_STATE_ESTABLISHED &&
                ((conn->adv_win < TCP_WIN_UPDATE_MIN && room >= TCP_WIN_UPDATE_MIN) ||
                 room >= conn->adv_win + TCP_RX_BUF / 2))
                tcp_send_seg(conn, TF_ACK, 0, 0);
            return (int)n;
        }
        if (conn->remote_fin && conn->rx_len == 0) return 0;
    }
    return -1;
}

void tcp_close(TcpConn *conn) {
    uint32_t fin_seq = 0;
    int sent_fin = 0;
    if (conn->state == TCP_STATE_ESTABLISHED ||
        conn->state == TCP_STATE_CLOSE_WAIT) {
        fin_seq = conn->snd_seq;
        tcp_send_seg(conn, TF_FIN | TF_ACK, 0, 0);
        conn->snd_seq++;
        sent_fin = 1;
        conn->state = (conn->state == TCP_STATE_CLOSE_WAIT)
                    ? TCP_STATE_LAST_ACK
                    : TCP_STATE_FIN_WAIT_1;
    }
    // Espera o fim da conversa (ate uns 3 s), reenviando o FIN se ele se perder
    uint32_t t0 = timer_get_ticks();
    uint32_t next = TCP_RTO_INIT;
    while (timer_get_ticks() - t0 < 3000) {
        net_poll();
        if (conn->state == TCP_STATE_CLOSED) break;
        if (sent_fin && timer_get_ticks() - t0 >= next &&
            (conn->state == TCP_STATE_FIN_WAIT_1 || conn->state == TCP_STATE_LAST_ACK)) {
            tcp_resend_at(conn, fin_seq, TF_FIN | TF_ACK, 0, 0);
            next *= 2;
        }
    }
    conn->state = TCP_STATE_CLOSED;
    g_conn = 0;
}

// ---- Recepção ----

void tcp_handle(const uint8_t *src_ip, const uint8_t *data, uint16_t len) {
    if (!g_conn || len < 20) return;

    const TcpHdr *hdr = (const TcpHdr *)data;
    uint16_t dst_port = htons(hdr->dst_port);
    uint16_t src_port = htons(hdr->src_port);
    uint8_t  flags    = hdr->flags;
    uint32_t seq      = htonl(hdr->seq);
    uint8_t  hlen     = (uint8_t)((hdr->data_off >> 4) * 4);

    TcpConn *conn = g_conn;

    // Verifica se é para esta conexão
    if (dst_port != conn->local_port)  return;
    if (src_port != conn->remote_port) return;
    for (int i = 0; i < 4; i++)
        if (src_ip[i] != conn->remote_ip[i]) return;

#if TCP_DEBUG
    terminal_writestring("TCP recebido flags=");
    terminal_putchar('0' + (flags & 0xF));
    terminal_writestring(" estado=");
    terminal_putchar('0' + conn->state);
    terminal_putchar('\n');
#endif

    // O instante exato de chegada de cada pacote é uma fonte boa de jitter
    crypto_random_add(seq ^ timer_get_ticks());

    // RST: fecha imediatamente
    if (flags & TF_RST) { conn->state = TCP_STATE_CLOSED; return; }

    if (hlen < 20 || hlen > len) return;   // cabeçalho que não faz sentido: ignora
    uint16_t payload_len = (uint16_t)(len - hlen);
    const uint8_t *payload = data + hlen;

    // Registra o que o servidor ja confirmou (so aceita ACK dentro do que
    // realmente enviamos, ignorando lixo e ACKs velhos)
    if (flags & TF_ACK) {
        uint32_t ack = htonl(hdr->ack_seq);
        if ((int32_t)(ack - conn->snd_una) > 0 &&
            (int32_t)(conn->snd_seq - ack) >= 0)
            conn->snd_una = ack;
    }

    // ---- Máquina de estados ----
    if (conn->state == TCP_STATE_SYN_SENT) {
        if ((flags & (TF_SYN | TF_ACK)) == (TF_SYN | TF_ACK) &&
            tcp_acked(conn, conn->snd_seq)) {
            conn->rcv_ack = seq + 1;
            conn->state   = TCP_STATE_ESTABLISHED;
            tcp_send_seg(conn, TF_ACK, 0, 0);   // ACK do SYN-ACK
        }
        return;
    }

    if (conn->state == TCP_STATE_ESTABLISHED ||
        conn->state == TCP_STATE_FIN_WAIT_1  ||
        conn->state == TCP_STATE_FIN_WAIT_2  ||
        conn->state == TCP_STATE_CLOSE_WAIT) {

        // Dados recebidos
        if (payload_len > 0) {
            uint32_t space = TCP_RX_BUF - conn->rx_len;
            int accepted = (seq == conn->rcv_ack && payload_len <= space);
            if (accepted) {
                // Segmento exatamente na ordem e com espaço: aceita
                uint32_t w = (conn->rx_head + conn->rx_len) & (TCP_RX_BUF - 1);   // onde escrever
                for (uint32_t i = 0; i < payload_len; i++) {
                    conn->rx_buf[w] = payload[i];
                    w = (w + 1) & (TCP_RX_BUF - 1);
                }
                conn->rx_len  += payload_len;
                conn->rcv_ack += payload_len;
            }
            // Em qualquer caso responde com o ACK atual. Se o segmento veio
            // fora de ordem, repetido ou sem espaço, esse ACK repetido avisa
            // o servidor do que a gente realmente tem (ele retransmite).
            tcp_send_seg(conn, TF_ACK, 0, 0);
            if (!accepted) return;   // não aceitamos esse segmento, então ignora o resto dele (FIN etc.)
        }

        // ACK do nosso FIN
        if (conn->state == TCP_STATE_FIN_WAIT_1 && tcp_acked(conn, conn->snd_seq))
            conn->state = TCP_STATE_FIN_WAIT_2;

        // FIN do remoto
        if (flags & TF_FIN) {
            conn->rcv_ack++;
            conn->remote_fin = 1;
            tcp_send_seg(conn, TF_ACK, 0, 0);
            if (conn->state == TCP_STATE_FIN_WAIT_2 ||
                conn->state == TCP_STATE_FIN_WAIT_1)
                conn->state = TCP_STATE_CLOSED;
            else
                conn->state = TCP_STATE_CLOSE_WAIT;
        }
    }

    if (conn->state == TCP_STATE_LAST_ACK) {
        if ((flags & TF_ACK) && tcp_acked(conn, conn->snd_seq)) conn->state = TCP_STATE_CLOSED;
    }
}
