#ifndef ENV_H
#define ENV_H

// Variaveis de ambiente com dois escopos:
//   local  - so do terminal (tty) onde foi criada; some quando o terminal fecha
//   global - vale em todos os terminais; e a unica que vai pro disco sozinha
// Na hora de ler, vale a local; se nao tem, a global. Alem delas existem as variaveis
// embutidas (somente leitura): PWD, DRIVE, TTY e TTYNAME.

#define ENV_NAME_LEN  24      // tamanho maximo do nome
#define ENV_VAL_LEN   255     // tamanho maximo do valor
#define ENV_MAX_VARS  128     // quantas variaveis cabem em cada escopo

#define ENV_LOCAL     0
#define ENV_GLOBAL    1

// Codigos de erro (negativos)
#define ENV_EBADNAME  (-1)    // nome invalido (use letras, numeros e _; nao comeca com numero)
#define ENV_EMEM      (-2)    // sem memoria
#define ENV_EFULL     (-3)    // escopo cheio
#define ENV_ELONG     (-4)    // valor maior que ENV_VAL_LEN
#define ENV_ERESERVED (-5)    // nome das variaveis embutidas
#define ENV_ENOTFOUND (-6)    // a variavel nao existe

const char *env_strerror(int rc);

// Carrega as variaveis globais de C:/.VAR/ENV.VAR (depois do vfs_init). Sem arquivo, nao faz nada.
void env_init(void);

// Valor da variavel: local do terminal ativo, depois global, depois embutida. "" se nao existe.
// O ponteiro vale ate a proxima chamada a env_*; copie se precisar guardar.
const char *env_get(const char *name);

// De onde vem a variavel: 0 = nao existe, 1 = local, 2 = global, 3 = embutida (valor em *value, se value != 0)
int env_where(const char *name, const char **value);

int  env_valid_name(const char *name);
int  env_set(const char *name, const char *value);           // local do terminal ativo
int  env_set_global(const char *name, const char *value);
int  env_unset(const char *name, int scope);                 // 0 ou ENV_ENOTFOUND
int  env_export(const char *name);                           // passa a local pra global

// Percorrer um escopo em ordem alfabetica
int  env_count(int scope);
int  env_at(int scope, int i, const char **name, const char **value);

// Expande no texto: $NOME  ${NOME}  ${NOME:-padrao}  ${NOME:+outro}  ${NOME:=padrao}  ${#NOME}
// e \$ (cifrao literal). $ solto e deixado como esta.
void env_expand(const char *src, char *dst, int dst_len);

// Libera as variaveis locais do terminal n (ao fechar o terminal)
void env_free_tty(int n);

// Disco: tty < 0 = globais (C:/.VAR/ENV.VAR); senao as locais do terminal (C:/.VAR/ENVn.VAR, n em hexa).
// save devolve 0 ou erro do vfs; load devolve quantas variaveis leu, ou erro (VFS_ENOENT se nao tem arquivo).
int  env_save(int tty);
int  env_load(int tty);

#endif
