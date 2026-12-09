#ifndef DHCP_H
#define DHCP_H
#include <stdint.h>

// Cliente DHCP: pede IP, mascara, gateway e DNS pra rede em vez de usar os
// valores fixos do QEMU.
//
// dhcp_run() faz a conversa toda (DISCOVER -> OFFER -> REQUEST -> ACK) e, se
// der certo, preenche net_ip, net_mask, net_gw e a lista de DNS. Se ninguem
// responder dentro do prazo, nao mexe em nada: continua valendo a configuracao
// que ja estava la (a do QEMU, por padrao).
//
// Retorna 1 se pegou um endereco, 0 se nao.
int dhcp_run(uint32_t timeout_ms);

// 1 se a configuracao atual veio de um servidor DHCP
int dhcp_bound(void);

// Dados do ultimo lease (so valem se dhcp_bound() for 1)
const uint8_t *dhcp_server_ip(void);
uint32_t       dhcp_lease_secs(void);

#endif
