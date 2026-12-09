#ifndef DNS_H
#define DNS_H
#include <stdint.h>

// Resolve hostname → IPv4. Retorna 1 se resolvido, 0 se falha/timeout.
int dns_resolve(const char *hostname, uint8_t ip_out[4], uint32_t timeout_ms);

// Servidores DNS configurados (os mesmos que dns_resolve usa). dns_server(i) devolve 0 se i for invalido.
int dns_server_count(void);
const uint8_t *dns_server(int i);

// Substitui os servidores DNS (n enderecos IPv4 de 4 bytes em sequencia, ate 4).
void dns_set_servers(const uint8_t *list, int n);

#endif
