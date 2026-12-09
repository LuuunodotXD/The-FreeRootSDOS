#ifndef SCRIPT_H
#define SCRIPT_H

// Motor dos scripts .cha.
//
// Linguagem (uma instrucao por linha; goto/if/return/shift so valem no comeco da linha,
// o que vem depois de ';' e entregue para a shell):
//   # texto   ::  texto   rem texto     comentario
//   :nome                               rotulo (alvo de goto)
//   goto nome                           pula para o rotulo
//   if [not] exist <caminho> <cmd>      executa <cmd> se o arquivo/pasta existir (ou nao)
//   if [not] <a> == <b> <cmd>           compara dois textos (sem diferenciar maiusculas)
//   shift                               descarta %1 e move os outros argumentos
//   pause                               espera uma tecla
//   return                              termina o script ("exit" e o da shell: fecha o terminal)
//   %1 .. %9, %*                        argumentos passados na chamada ("meuscript a b c")
//   $VAR / ${VAR}                       variaveis de ambiente (expandidas pela shell)
// Textos com espaco entram entre aspas: if "%1" == "ola mundo" echo oi
// Esc interrompe um script em execucao.

// 'text' = conteudo do script, 'args' = o que veio depois do nome ("" se nada),
// 'exec' = quem executa uma linha de comando (a propria shell).
void script_run(const char *text, const char *args, void (*exec)(char *line));

#endif
