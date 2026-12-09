#ifndef KMALLOC_H
#define KMALLOC_H

#include <stdint.h>

// Inicializa o heap -- chame uma vez em kernel_main
void  kmalloc_init(void);

// Aloca 'size' bytes; retorna 0 se nao ha espaco
void *kmalloc(uint32_t size);

// Libera um bloco alocado por kmalloc (ignora blocos pinned e ponteiros inválidos)
void  kfree(void *ptr);

// Bloco "pinned": pertence a um cache do sistema de arquivos. kfree() comum não
// o libera; só kfree_owned() (usado pelo próprio dono).
void *kmalloc_pinned(uint32_t size);
void  kfree_owned(void *ptr);

// Debug: bytes livres e tamanho total (dados) do heap
uint32_t kmalloc_free(void);
uint32_t kmalloc_total(void);

#endif
