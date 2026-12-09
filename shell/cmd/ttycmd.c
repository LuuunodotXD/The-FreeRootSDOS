// ttycmd.c - comandos dos terminais virtuais (so no modo texto; o Balloon tem as proprias janelas).
//
//   tty [list]            mostra os terminais (* = o atual)
//   tty new [N]           abre um terminal novo (o primeiro livre, ou o N) e ja vai pra ele
//   tty switch N | tty N  vai pro terminal N (Alt+F1..F8 faz o mesmo)
//   tty kill N            fecha o terminal N (some o estado e as variaveis locais dele)
//   tty name [N] NOME     da um nome ao terminal (sem N = o atual)
//   tty run N comando     comando que roda quando o terminal N abre pela primeira vez
//   tty save              grava quais terminais abrem, nomes e comandos em C:/.VAR/TTY.VAR
//   exit                  fecha o terminal atual e volta pro 0
// N vale em decimal (0 a 15) ou em hexa (0xF).
#include <stdint.h>
#include "ttycmd.h"
#include "tty.h"
#include "env.h"
#include "terminal.h"
#include "vfs.h"

static void say(const char *s) { terminal_writestring(s); }
static void say_num(int v) {
    char b[12]; int i = 11; b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    terminal_writestring(b + i);
}
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void pad(const char *s, int w) { say(s); for (int i = slen(s); i < w; i++) terminal_putchar(' '); }

static const char *word_after(const char *cmd, const char *p) {
    while (*p) { char c = *cmd++; if (c >= 'A' && c <= 'Z') c += 32; if (c != *p++) return 0; }
    if (*cmd && *cmd != ' ') return 0;
    while (*cmd == ' ') cmd++;
    return cmd;
}

// Numero de terminal no comeco de *a (decimal ou 0xHEX). Avanca *a. -1 = nao e numero valido.
static int take_num(const char **a) {
    const char *p = *a;
    int v = 0, digits = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        for (;; p++, digits++) {
            if (*p >= '0' && *p <= '9') v = v * 16 + (*p - '0');
            else if (*p >= 'a' && *p <= 'f') v = v * 16 + (*p - 'a' + 10);
            else if (*p >= 'A' && *p <= 'F') v = v * 16 + (*p - 'A' + 10);
            else break;
        }
    } else {
        for (; *p >= '0' && *p <= '9'; p++, digits++) { v = v * 10 + (*p - '0'); if (v > 99) return -1; }
    }
    if (!digits || (*p && *p != ' ')) return -1;
    if (v >= TTY_MAX) return -1;
    while (*p == ' ') p++;
    *a = p;
    return v;
}

// No Balloon a saida e das janelas: trocar de terminal de texto bagunçaria a tela
static int can_switch(void) {
    if (terminal_hooked()) { say("Os terminais so trocam no modo texto (fora do Balloon).\n"); return 0; }
    return 1;
}

static void hint_keys(int n) {
    if (n < 8)       { say("  (Alt+F"); say_num(n + 1); say(" volta pra ele)\n"); }
    else if (n < 12) { say("  (Ctrl+Alt+F"); say_num(n - 7); say(" volta pra ele)\n"); }
    else             { say("  (volte com: tty switch "); say_num(n); say(")\n"); }
}

static int is_free(int i) { tty_t *t = tty_get(i); return !t->active && !t->killed; }

static void do_list(void) {
    say("   N  NOME         ESTADO\n");
    int cur = tty_current();
    for (int i = 0; i < TTY_MAX; i++) {
        tty_t *t = tty_get(i);
        if (is_free(i)) continue;
        say(i == cur ? " * " : "   ");
        char nb[4]; int ni = 0; if (i >= 10) nb[ni++] = (char)('0' + i / 10); nb[ni++] = (char)('0' + i % 10); nb[ni] = 0;
        pad(nb, 3);
        pad(tty_name(i), 13);
        say(t->killed ? "bloqueado" : (i == cur ? "atual" : "aberto"));
        if (t->run_cmd[0]) { say("   run: "); say(t->run_cmd); }
        terminal_putchar('\n');
    }
    int any = 0;                                              // "livres: 2-4, 6, 9-15"
    for (int i = 0; i < TTY_MAX; i++) {
        if (!is_free(i)) continue;
        int j = i;
        while (j + 1 < TTY_MAX && is_free(j + 1)) j++;
        say(any ? ", " : "livres: ");
        say_num(i);
        if (j > i) { terminal_putchar('-'); say_num(j); }
        any = 1;
        i = j;
    }
    if (any) terminal_putchar('\n');
}

static void do_new(const char *a) {
    int n = -1;
    if (*a) { n = take_num(&a); if (n < 0 || *a) { say("tty: numero de terminal invalido (0 a 15)\n"); return; } }
    int r = tty_open(n);
    if (r < 0) { say(n >= 0 ? "tty: esse terminal esta bloqueado\n" : "tty: nao tem terminal livre\n"); return; }
    say("Terminal "); say_num(r); say(" aberto.\n");
    if (r == tty_current()) return;
    if (!can_switch()) return;
    shell_request_tty_switch(r);
    hint_keys(r);
}

static void do_switch(const char *a) {
    int n = take_num(&a);
    if (n < 0 || *a) { say("Uso: tty switch <N>   (N de 0 a 15)\n"); return; }
    if (!tty_exists(n)) { say("tty: esse terminal nao esta aberto (use: tty new "); say_num(n); say(")\n"); return; }
    if (n == tty_current()) { say("Voce ja esta no terminal "); say_num(n); say(".\n"); return; }
    if (!can_switch()) return;
    shell_request_tty_switch(n);
}

static void do_kill(const char *a) {
    int n = take_num(&a);
    if (n < 0 || *a) { say("Uso: tty kill <N>\n"); return; }
    int rc = tty_close(n);
    if (rc == -2) { say("tty: o terminal 0 e o principal e nao fecha\n"); return; }
    if (rc < 0)   { say("tty: esse terminal nao esta aberto\n"); return; }
    say("Terminal "); say_num(n); say(" fechado.\n");
    if (n == tty_current() && can_switch()) shell_request_tty_switch(0);
}

static void do_name(const char *a) {
    int n = tty_current();
    const char *p = a;
    int num = take_num(&p);
    if (num >= 0 && *p) { n = num; a = p; }                  // "tty name 2 trabalho"
    if (!*a) { say("Uso: tty name [N] <nome>   (letras, numeros, _ e -; ate 11 caracteres)\n"); return; }
    if (!tty_exists(n)) { say("tty: esse terminal nao esta aberto\n"); return; }
    if (tty_set_name(n, a) < 0) { say("tty: nome invalido (letras, numeros, _ e -; ate 11 caracteres)\n"); return; }
    say("Terminal "); say_num(n); say(" agora se chama "); say(tty_name(n)); terminal_putchar('\n');
}

static void do_run(const char *a) {
    int n = take_num(&a);
    if (n < 0) { say("Uso: tty run <N> <comando>\n"); return; }
    if (!tty_exists(n)) { say("tty: esse terminal nao esta aberto\n"); return; }
    if (tty_set_run(n, a) < 0) { say("tty: comando longo demais\n"); return; }
    say(*a ? "Comando guardado: roda quando o terminal abrir pela primeira vez.\n" : "Comando removido.\n");
}

int tty_shell_command(const char *cmd) {
    const char *a, *r;
    if (word_after(cmd, "exit")) {
        if (tty_current() == 0) { say("Este e o terminal principal (0): nao da pra sair. Use poweroff pra desligar.\n"); return 1; }
        if (!can_switch()) return 1;
        tty_close(tty_current());
        shell_request_tty_switch(0);
        return 1;
    }
    if (!(a = word_after(cmd, "tty"))) return 0;
    if (!*a || word_after(a, "list")) { do_list(); return 1; }
    if ((r = word_after(a, "new")))    { do_new(r);    return 1; }
    if ((r = word_after(a, "switch"))) { do_switch(r); return 1; }
    if ((r = word_after(a, "kill")))   { do_kill(r);   return 1; }
    if ((r = word_after(a, "name")))   { do_name(r);   return 1; }
    if ((r = word_after(a, "run")))    { do_run(r);    return 1; }
    if (word_after(a, "save")) {
        int rc = tty_save_config();
        if (rc < 0) { say("tty: "); say(vfs_strerror(rc)); terminal_putchar('\n'); }
        else say("Configuracao gravada em C:/.VAR/TTY.VAR\n");
        return 1;
    }
    const char *p = a;
    int n = take_num(&p);
    if (n >= 0 && !*p) { do_switch(a); return 1; }            // "tty 2"
    say("Uso: tty [list | new [N] | switch N | kill N | name [N] NOME | run N CMD | save]\n");
    return 1;
}
