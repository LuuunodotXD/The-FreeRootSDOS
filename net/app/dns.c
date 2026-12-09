#include "dns.h"
#include "udp.h"
#include "net.h"
#include "idt.h"
#include "terminal.h"
#include <stdint.h>

// 1 = imprime uma linha de diagnostico quando a resolucao falha
#define DNS_DEBUG 1

#define DNS_PORT        53
#define DNS_SRC_PORT    1053
#define DNS_RETRY_MS    1000   // retransmite a consulta a cada 1s
#define DNS_MAX_SENDS   4

// Servidores tentados em rodizio a cada (re)envio. O proxy DNS do slirp
// (10.0.2.3) depende do QEMU achar o resolvedor do host e pode simplesmente
// nao responder (ex.: Termux/Android); os publicos saem como UDP normal
// pelo NAT do slirp, sem passar por esse proxy.
// A lista pode ser trocada em tempo de execucao (o DHCP faz isso), por isso
// nao e const. Cabem ate DNS_MAX_SERVERS entradas.
#define DNS_MAX_SERVERS 4
static uint8_t dns_servers[DNS_MAX_SERVERS][4] = {
    {10, 0, 2, 3},     // proxy DNS do QEMU user-mode
    {8, 8, 8, 8},      // Google
    {1, 1, 1, 1},      // Cloudflare
};
static int dns_nservers = 3;
#define DNS_NSERVERS dns_nservers

// ---- Cache ----
#define DNS_CACHE_SIZE  8
typedef struct { char name[64]; uint8_t ip[4]; int valid; } DnsEntry;
static DnsEntry dns_cache[DNS_CACHE_SIZE];

static int str_eq(const char *a, const char *b) {
    int i = 0;
    while (a[i] && a[i] == b[i]) i++;
    return !a[i] && !b[i];
}

static int cache_lookup(const char *name, uint8_t ip[4]) {
    for (int i = 0; i < DNS_CACHE_SIZE; i++) {
        if (!dns_cache[i].valid) continue;
        if (str_eq(dns_cache[i].name, name)) {
            for (int j = 0; j < 4; j++) ip[j] = dns_cache[i].ip[j];
            return 1;
        }
    }
    return 0;
}

static void cache_store(const char *name, const uint8_t ip[4]) {
    int slot = 0;
    for (int i = 0; i < DNS_CACHE_SIZE; i++) {
        if (!dns_cache[i].valid) { slot = i; break; }
    }
    int j = 0;
    while (name[j] && j < 63) { dns_cache[slot].name[j] = name[j]; j++; }
    dns_cache[slot].name[j] = 0;
    for (int k = 0; k < 4; k++) dns_cache[slot].ip[k] = ip[k];
    dns_cache[slot].valid = 1;
}

// ---- Codifica "www.google.com" -> \x03www\x06google\x03com\x00 ----
static int encode_name(const char *name, uint8_t *out, int maxlen) {
    int pos = 0;
    while (*name) {
        int len = 0;
        const char *p = name;
        while (*p && *p != '.') { p++; len++; }
        if (pos + 1 + len >= maxlen) return -1;
        out[pos++] = (uint8_t)len;
        for (int i = 0; i < len; i++) out[pos++] = (uint8_t)name[i];
        name += len;
        if (*name == '.') name++;
    }
    if (pos >= maxlen) return -1;
    out[pos++] = 0;
    return pos;
}

// ---- Avanca alem de um nome DNS (lida com compressao) ----
static int skip_name(const uint8_t *msg, int mlen, int off) {
    int first = -1;
    while (off < mlen) {
        uint8_t b = msg[off];
        if ((b & 0xC0) == 0xC0) {
            if (first < 0) first = off + 2;
            if (off + 1 >= mlen) return -1;
            off = ((b & 0x3F) << 8) | msg[off + 1];
        } else if (b == 0) {
            if (first < 0) first = off + 1;
            return first;
        } else {
            off += 1 + b;
        }
    }
    return -1;
}

// ---- Estado da resposta ----
static volatile int     got_reply = 0;
static volatile uint8_t reply_ip[4];
static uint16_t         query_id  = 0xAB00;

extern uint32_t net_dbg_frames, net_dbg_ip, net_dbg_ip_ok, net_dbg_ip_drop;
extern uint32_t net_dbg_udp_in, net_dbg_udp_nomatch;
extern uint16_t net_dbg_udp_last_port;

// Diagnostico: quantos pacotes chegaram na porta e por que o ultimo foi recusado
static uint32_t    dbg_rx_calls;
static const char *dbg_reason;

// ---- Callback UDP ----
static void dns_rx(const uint8_t *src_ip, uint16_t src_port,
                   const uint8_t *data, uint16_t len) {
    (void)src_ip; (void)src_port;
    dbg_rx_calls++;
    if (len < 12) { dbg_reason = "curto"; return; }

    uint16_t id      = (uint16_t)((data[0] << 8) | data[1]);
    uint16_t flags   = (uint16_t)((data[2] << 8) | data[3]);
    uint16_t qdcount = (uint16_t)((data[4] << 8) | data[5]);
    uint16_t ancount = (uint16_t)((data[6] << 8) | data[7]);

    if (id != query_id)          { dbg_reason = "id";      return; }
    if (!(flags & 0x8000))       { dbg_reason = "nao-resp"; return; }
    if ((flags & 0x000F) != 0)   { dbg_reason = "rcode";   return; }
    if (ancount == 0)            { dbg_reason = "sem-resp"; return; }

    int pos = 12;
    for (int i = 0; i < qdcount && pos < len; i++) {
        pos = skip_name(data, len, pos);
        if (pos < 0) { dbg_reason = "parse"; return; }
        pos += 4;  // QTYPE + QCLASS
    }

    for (int i = 0; i < ancount && pos < len; i++) {
        pos = skip_name(data, len, pos);
        if (pos < 0 || pos + 10 > len) { dbg_reason = "parse"; return; }
        uint16_t type  = (uint16_t)((data[pos]   << 8) | data[pos+1]);
        uint16_t rdlen = (uint16_t)((data[pos+8] << 8) | data[pos+9]);
        pos += 10;
        if (pos + rdlen > len) { dbg_reason = "parse"; return; }
        if (type == 1 && rdlen == 4) {  // registro A
            for (int k = 0; k < 4; k++) reply_ip[k] = data[pos + k];
            got_reply = 1;
            return;
        }
        pos += rdlen;
    }
    dbg_reason = "sem-A";
}

static void dbg_put_num(uint32_t v) {
    char t[12]; int n = 0;
    if (v == 0) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) terminal_putchar(t[--n]);
}

// ---- API publica ----
int dns_resolve(const char *hostname, uint8_t ip_out[4], uint32_t timeout_ms) {
    if (cache_lookup(hostname, ip_out)) return 1;

    static uint8_t buf[512];
    query_id++;

    // Cabecalho DNS
    buf[0]  = (uint8_t)(query_id >> 8);
    buf[1]  = (uint8_t)(query_id & 0xFF);
    buf[2]  = 0x01; buf[3]  = 0x00;   // flags: RD=1
    buf[4]  = 0x00; buf[5]  = 0x01;   // QDCOUNT=1
    buf[6]  = 0x00; buf[7]  = 0x00;   // ANCOUNT=0
    buf[8]  = 0x00; buf[9]  = 0x00;
    buf[10] = 0x00; buf[11] = 0x00;

    int nlen = encode_name(hostname, buf + 12, (int)(sizeof(buf) - 16));
    if (nlen < 0) return 0;

    int pos = 12 + nlen;
    buf[pos++] = 0x00; buf[pos++] = 0x01;  // QTYPE = A
    buf[pos++] = 0x00; buf[pos++] = 0x01;  // QCLASS = IN

    udp_listen(DNS_SRC_PORT, dns_rx);
    got_reply   = 0;
    dbg_rx_calls = 0;
    dbg_reason   = "nenhum";
    uint32_t f0 = net_dbg_frames, i0 = net_dbg_ip, u0 = net_dbg_udp_in, d0 = net_dbg_ip_drop, n0 = net_dbg_udp_nomatch;

    // 1o envio (pode bloquear no ARP; o relogio da espera so comeca depois)
    int sends = 1;
    int first_ret = udp_send(dns_servers[0], DNS_PORT, DNS_SRC_PORT, buf, (uint16_t)pos);

    uint32_t t0 = timer_get_ticks();
    uint32_t last_send = 0;
    while (timer_get_ticks() - t0 < timeout_ms) {
        net_poll();
        if (got_reply) {
            for (int k = 0; k < 4; k++) ip_out[k] = reply_ip[k];
            cache_store(hostname, ip_out);
            udp_listen(DNS_SRC_PORT, 0);
            return 1;
        }
        // UDP nao garante entrega: retransmite a mesma consulta (mesmo id)
        uint32_t el = timer_get_ticks() - t0;
        if (sends < DNS_MAX_SENDS && el - last_send >= DNS_RETRY_MS) {
            udp_send(dns_servers[sends % DNS_NSERVERS], DNS_PORT, DNS_SRC_PORT, buf, (uint16_t)pos);
            sends++;
            last_send = el;
        }
    }
    udp_listen(DNS_SRC_PORT, 0);

#if DNS_DEBUG
    terminal_writestring("\n[dns] falhou: envios=");
    dbg_put_num((uint32_t)sends);
    terminal_writestring(" 1o_send=");
    if (first_ret < 0) { terminal_putchar('-'); dbg_put_num((uint32_t)(-first_ret)); }
    else               dbg_put_num((uint32_t)first_ret);
    terminal_writestring(" rx=");
    dbg_put_num(dbg_rx_calls);
    terminal_writestring(" motivo=");
    terminal_writestring(dbg_reason);
    terminal_writestring("\n[net] frames=");
    dbg_put_num(net_dbg_frames - f0);
    terminal_writestring(" ip=");
    dbg_put_num(net_dbg_ip - i0);
    terminal_writestring(" ip_drop=");
    dbg_put_num(net_dbg_ip_drop - d0);
    terminal_writestring(" udp=");
    dbg_put_num(net_dbg_udp_in - u0);
    terminal_writestring(" sem_listener=");
    dbg_put_num(net_dbg_udp_nomatch - n0);
    terminal_writestring(" porta=");
    dbg_put_num(net_dbg_udp_last_port);
    terminal_putchar('\n');
#else
    (void)first_ret;
#endif
    return 0;
}

// Para a interface grafica e o ifconfig mostrarem os servidores que realmente estao em uso
int dns_server_count(void) { return DNS_NSERVERS; }
// Troca a lista (list = n enderecos de 4 bytes seguidos). Primeiro o que o DHCP
// mandou; depois 8.8.8.8 de reserva se ainda couber, pra nao ficar sem saida
// caso o servidor do roteador seja ruim. Limpa o cache, que pode ter respostas
// da rede anterior.
void dns_set_servers(const uint8_t *list, int n) {
    int k = 0;
    for (int i = 0; i < n && k < DNS_MAX_SERVERS; i++, k++)
        for (int j = 0; j < 4; j++) dns_servers[k][j] = list[i * 4 + j];
    if (k == 0) return;                          // lista vazia: mantem a atual
    if (k < DNS_MAX_SERVERS) {
        dns_servers[k][0] = 8; dns_servers[k][1] = 8;
        dns_servers[k][2] = 8; dns_servers[k][3] = 8;
        k++;
    }
    dns_nservers = k;
    for (int i = 0; i < DNS_CACHE_SIZE; i++) dns_cache[i].valid = 0;
}

const uint8_t *dns_server(int i) { return (i >= 0 && i < DNS_NSERVERS) ? dns_servers[i] : 0; }
