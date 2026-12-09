// Cliente DHCP (RFC 2131), so o necessario: DISCOVER, REQUEST e a leitura das
// opcoes que a gente usa. Sem renovacao automatica (nao tem timer em segundo
// plano); rodar "dhcp" de novo renova na mao.
#include "dhcp.h"
#include "net.h"
#include "ip.h"
#include "udp.h"
#include "dns.h"
#include "idt.h"
#include <stdint.h>

#define DHCP_SERVER_PORT 67
#define DHCP_CLIENT_PORT 68

#define DHCPDISCOVER 1
#define DHCPOFFER    2
#define DHCPREQUEST  3
#define DHCPNAK      6
#define DHCPACK      5

#define BOOTP_LEN    240          // cabecalho fixo + magic cookie
#define OPT_MAX      64           // nossas opcoes cabem folgado nisso

// ---- Estado da conversa (so existe uma por vez) ----
static uint32_t g_xid;
static int      g_want;           // que mensagem estamos esperando: OFFER, ACK ou 0
static int      g_got;            // o que chegou: 0 nada, DHCPOFFER, DHCPACK ou DHCPNAK
static uint8_t  g_yiaddr[4], g_server[4], g_mask[4], g_router[4];
static uint8_t  g_dns[4 * 4];
static int      g_ndns, g_has_mask, g_has_router;
static uint32_t g_lease;

static int      g_bound = 0;
static uint8_t  g_bound_server[4];
static uint32_t g_bound_lease;

int dhcp_bound(void)               { return g_bound; }
const uint8_t *dhcp_server_ip(void) { return g_bound_server; }
uint32_t dhcp_lease_secs(void)     { return g_bound_lease; }

// ---- Resposta do servidor ----
static void dhcp_rx(const uint8_t *src_ip, uint16_t src_port,
                    const uint8_t *d, uint16_t len) {
    (void)src_ip; (void)src_port;
    if (!g_want || g_got) return;               // ninguem esperando, ou ja chegou algo
    if (len < BOOTP_LEN + 3) return;
    if (d[0] != 2) return;                      // so respostas (BOOTREPLY)
    uint32_t xid = ((uint32_t)d[4] << 24) | ((uint32_t)d[5] << 16) | ((uint32_t)d[6] << 8) | d[7];
    if (xid != g_xid) return;                   // conversa de outra maquina
    for (int i = 0; i < 6; i++) if (d[28 + i] != net_mac[i]) return;
    if (d[236] != 99 || d[237] != 130 || d[238] != 83 || d[239] != 99) return;   // magic cookie

    int type = 0, nd = 0, hm = 0, hr = 0;
    uint8_t srv[4] = {0, 0, 0, 0}, mask[4] = {0}, router[4] = {0}, dns[16];
    uint32_t lease = 0;

    int p = BOOTP_LEN;
    while (p < len) {
        uint8_t code = d[p++];
        if (code == 0) continue;                // padding
        if (code == 255) break;                 // fim
        if (p >= len) break;
        uint8_t olen = d[p++];
        if (p + olen > len) break;              // opcao cortada: para por aqui
        const uint8_t *o = d + p;
        if      (code == 53 && olen >= 1) type = o[0];
        else if (code == 54 && olen >= 4) { for (int i = 0; i < 4; i++) srv[i] = o[i]; }
        else if (code == 1  && olen >= 4) { for (int i = 0; i < 4; i++) mask[i] = o[i]; hm = 1; }
        else if (code == 3  && olen >= 4) { for (int i = 0; i < 4; i++) router[i] = o[i]; hr = 1; }
        else if (code == 6  && olen >= 4) {
            for (int k = 0; k + 4 <= olen && nd < 4; k += 4, nd++)
                for (int i = 0; i < 4; i++) dns[nd * 4 + i] = o[k + i];
        }
        else if (code == 51 && olen >= 4)
            lease = ((uint32_t)o[0] << 24) | ((uint32_t)o[1] << 16) | ((uint32_t)o[2] << 8) | o[3];
        p += olen;
    }

    if (type == DHCPNAK && g_want == DHCPACK) { g_got = DHCPNAK; return; }
    if (type != g_want) return;                 // nao e o que estamos esperando

    for (int i = 0; i < 4; i++) { g_yiaddr[i] = d[16 + i]; g_server[i] = srv[i]; }
    if (!srv[0] && !srv[1] && !srv[2] && !srv[3])          // servidor sem opcao 54: usa o IP de origem
        for (int i = 0; i < 4; i++) g_server[i] = src_ip[i];
    for (int i = 0; i < 4; i++) { g_mask[i] = mask[i]; g_router[i] = router[i]; }
    for (int i = 0; i < nd * 4; i++) g_dns[i] = dns[i];
    g_ndns = nd; g_has_mask = hm; g_has_router = hr; g_lease = lease;
    g_got = type;
}

// ---- Envio ----
// Manda pro broadcast direto na camada Ethernet: o ip_send precisa de ARP e do
// nosso IP, e a gente ainda nao tem IP (origem 0.0.0.0, destino 255.255.255.255).
static void dhcp_send(int type, const uint8_t *req_ip, const uint8_t *srv_id) {
    static uint8_t pkt[20 + 8 + BOOTP_LEN + OPT_MAX];
    for (int i = 0; i < (int)sizeof(pkt); i++) pkt[i] = 0;

    uint8_t *b = pkt + 28;                      // depois do IP (20) e do UDP (8)
    b[0] = 1;                                   // BOOTREQUEST
    b[1] = 1;                                   // hardware: Ethernet
    b[2] = 6;                                   // tamanho do MAC
    b[4] = (uint8_t)(g_xid >> 24); b[5] = (uint8_t)(g_xid >> 16);
    b[6] = (uint8_t)(g_xid >> 8);  b[7] = (uint8_t)g_xid;
    b[10] = 0x80;                               // flag broadcast: pede a resposta em broadcast,
                                                // ja que ainda nao temos IP pra receber unicast
    for (int i = 0; i < 6; i++) b[28 + i] = net_mac[i];
    b[236] = 99; b[237] = 130; b[238] = 83; b[239] = 99;

    uint8_t *o = b + BOOTP_LEN;
    *o++ = 53; *o++ = 1; *o++ = (uint8_t)type;
    if (req_ip) { *o++ = 50; *o++ = 4; for (int i = 0; i < 4; i++) *o++ = req_ip[i]; }
    if (srv_id) { *o++ = 54; *o++ = 4; for (int i = 0; i < 4; i++) *o++ = srv_id[i]; }
    static const char host[] = "freerootsdos";
    *o++ = 12; *o++ = (uint8_t)(sizeof(host) - 1);
    for (int i = 0; i < (int)sizeof(host) - 1; i++) *o++ = (uint8_t)host[i];
    *o++ = 55; *o++ = 4; *o++ = 1; *o++ = 3; *o++ = 6; *o++ = 51;   // mascara, gateway, DNS, lease
    *o++ = 255;

    uint16_t blen = (uint16_t)(o - b);
    if (blen < 300) blen = 300;                 // alguns servidores antigos exigem o minimo do BOOTP
    uint16_t ulen = (uint16_t)(8 + blen);
    uint16_t tlen = (uint16_t)(20 + ulen);

    uint8_t *u = pkt + 20;                      // UDP (checksum 0 e valido em IPv4)
    u[0] = DHCP_CLIENT_PORT >> 8; u[1] = DHCP_CLIENT_PORT & 0xFF;
    u[2] = DHCP_SERVER_PORT >> 8; u[3] = DHCP_SERVER_PORT & 0xFF;
    u[4] = (uint8_t)(ulen >> 8);  u[5] = (uint8_t)ulen;

    pkt[0] = 0x45;                              // IPv4, cabecalho de 20 bytes
    pkt[2] = (uint8_t)(tlen >> 8); pkt[3] = (uint8_t)tlen;
    pkt[8] = 64;                                // TTL
    pkt[9] = IP_PROTO_UDP;
    for (int i = 16; i < 20; i++) pkt[i] = 255; // destino 255.255.255.255 (origem fica 0.0.0.0)
    uint16_t ck = checksum16(pkt, 20);
    pkt[10] = (uint8_t)(ck >> 8); pkt[11] = (uint8_t)ck;

    static const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    net_send_eth(bcast, ETH_IP, pkt, tlen);
}

// Espera uma resposta do tipo 'want' por ate 'wait' ms. Retorna o tipo que chegou (0 = nada).
static int dhcp_wait(int want, uint32_t wait) {
    g_want = want; g_got = 0;
    uint32_t t0 = timer_get_ticks();
    while (timer_get_ticks() - t0 < wait) {
        net_poll();
        if (g_got) break;
    }
    int r = g_got;
    g_want = 0;
    return r;
}

int dhcp_run(uint32_t timeout_ms) {
    // xid: mistura o relogio com o MAC, assim duas maquinas ligadas juntas nao empatam
    g_xid = timer_get_ticks() * 2654435761u;
    for (int i = 0; i < 6; i++) g_xid = (g_xid << 5) ^ (g_xid >> 27) ^ net_mac[i];

    udp_listen(DHCP_CLIENT_PORT, dhcp_rx);

    uint32_t t0 = timer_get_ticks();
    uint32_t wait = 1000;
    int ok = 0;

    while (!ok && timer_get_ticks() - t0 < timeout_ms) {
        // 1) DISCOVER -> OFFER
        dhcp_send(DHCPDISCOVER, 0, 0);
        if (dhcp_wait(DHCPOFFER, wait) != DHCPOFFER) {
            if (wait < 4000) wait *= 2;         // ninguem respondeu: tenta de novo, com mais paciencia
            continue;
        }
        uint8_t offered[4], server[4];
        for (int i = 0; i < 4; i++) { offered[i] = g_yiaddr[i]; server[i] = g_server[i]; }

        // 2) REQUEST -> ACK (ate 2 tentativas)
        for (int k = 0; k < 2 && !ok; k++) {
            dhcp_send(DHCPREQUEST, offered, server);
            int r = dhcp_wait(DHCPACK, 2000);
            if (r == DHCPACK) ok = 1;
            else if (r == DHCPNAK) break;       // recusou: recomeca do DISCOVER
        }
    }
    udp_listen(DHCP_CLIENT_PORT, 0);
    if (!ok) return 0;

    // Aplica a configuracao
    for (int i = 0; i < 4; i++) net_ip[i] = g_yiaddr[i];
    if (g_has_mask) for (int i = 0; i < 4; i++) net_mask[i] = g_mask[i];
    if (g_has_router) for (int i = 0; i < 4; i++) net_gw[i] = g_router[i];
    if (g_ndns > 0) dns_set_servers(g_dns, g_ndns);
    for (int i = 0; i < 4; i++) g_bound_server[i] = g_server[i];
    g_bound_lease = g_lease;
    g_bound = 1;
    return 1;
}
