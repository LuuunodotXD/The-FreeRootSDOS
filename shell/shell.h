#ifndef SHELL_H
#define SHELL_H

void shell_init(void);
void shell_run(void);
void reboot(void);

// Executa uma linha de comando (suporta múltiplos separados por ';').
// Pode ser chamado externamente pelo terminal gráfico Balloon.
void parse_and_execute(char *line);

// Roda um comando em silencio e copia o que ele imprimiria para buf (n bytes).
// tail = 1 guarda o final da saida se ela nao couber. Devolve 0, ou -1 se ja havia captura.
int shell_capture(const char *cmd, char *buf, int n, int tail);

const char *vfs_read (const char *name, const char *ext);
int         vfs_write(const char *name, const char *ext,
                      const char *data, uint32_t size);
int        vfs_delete(const char *name, const char *ext, int is_dir);

#endif
