// tty.c -- multiplos terminais virtuais
#include <stdint.h>
#include "tty.h"
#include "env.h"
#include "terminal.h"
#include "vfs.h"
#include "kmalloc.h"
#include "io.h"

#ifndef VGA_ADDR
#define VGA_ADDR 0xB8000
#endif

#define TTY_CONFIG "C:/.VAR/TTY.VAR"

static tty_t    ttys[TTY_MAX];
static int      current_tty = 0;

// ----------------------------------------------------------------
// Utilitarios internos
// ----------------------------------------------------------------
static int  tty_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void tty_strncpy(char *d, const char *s, int max) {
    int i = 0; while (i < max - 1 && s[i]) { d[i] = s[i]; i++; } d[i] = '\0';
}
static int tty_strcmp(const char *a, const char *b) {
    while (*a && *b && *a == *b) { a++; b++; } return *a - *b;
}
static int tty_isspace(char c) { return c == ' ' || c == '\t' || c == '\r'; }

// Volta o terminal i ao estado de recem-criado (so o 0 nasce aberto)
static void tty_reset(int i) {
    tty_t *t = &ttys[i];
    t->active     = (i == 0);
    t->killed     = 0;
    t->started    = 0;
    t->drive      = 'C';
    for (int k = 0; k < TTY_CWD_N; k++) { t->cwd[k][0] = '/'; t->cwd[k][1] = 0; }
    t->show_time  = 0;
    t->show_drive = 1;
    t->name[0]    = '\0';
    t->run_cmd[0] = '\0';
    t->hist_count = 0;
    t->hist_head  = 0;
    t->fg = 0x0F;
    t->bg = 0x00;
    t->cursor_x = 0;
    t->cursor_y = 0;
    for (int j = 0; j < TTY_COLS * TTY_ROWS; j++) t->buf[j] = 0x0F20;   // espacos brancos sobre preto
}

// ----------------------------------------------------------------
// Parser do tty.var
// ----------------------------------------------------------------

// Extrai numero hex de "0xN)" ou "N)"
static int parse_tty_num(const char *s) {
    while (*s == ' ') s++;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    int v = 0;
    while (*s && *s != ')') {
        if (*s >= '0' && *s <= '9') v = v * 16 + (*s - '0');
        else if (*s >= 'a' && *s <= 'f') v = v * 16 + (*s - 'a' + 10);
        else if (*s >= 'A' && *s <= 'F') v = v * 16 + (*s - 'A' + 10);
        s++;
    }
    return v;
}

// Retorna ponteiro para texto apos ")"
static const char *after_paren(const char *s) {
    while (*s && *s != ')') s++;
    if (*s == ')') s++;
    while (*s == ' ') s++;
    return s;
}

static int starts(const char *p, const char *w) {
    while (*w) if (*p++ != *w++) return 0;
    return 1;
}

static void parse_tty_var(const char *data) {
    const char *p = data;
    while (*p) {
        while (*p && (*p == '\n' || tty_isspace(*p))) p++;
        if (!*p) break;
        if (*p == '#') { while (*p && *p != '\n') p++; continue; }

        if (tty_strcmp(p, "end") == 0 ||
            (starts(p, "end") && (p[3] == '\n' || p[3] == '\r' || !p[3]))) break;

        if (starts(p, "start(")) {                       // start(0xN): o terminal abre sozinho
            int n = parse_tty_num(p + 6);
            if (n > 0 && n < TTY_MAX) ttys[n].active = 1;
            while (*p && *p != '\n') p++;
            continue;
        }
        if (starts(p, "kill(")) {                        // kill(0xN): o terminal fica bloqueado
            int n = parse_tty_num(p + 5);
            if (n > 0 && n < TTY_MAX) { ttys[n].killed = 1; ttys[n].active = 0; }
            while (*p && *p != '\n') p++;
            continue;
        }
        if (starts(p, "run(")) {                         // run(0xN) comando
            int n = parse_tty_num(p + 4);
            const char *cmd = after_paren(p + 4);
            const char *end = cmd;
            while (*end && *end != '\n' && *end != '\r') end++;
            if (n >= 0 && n < TTY_MAX) {
                int len = (int)(end - cmd);
                if (len >= (int)sizeof ttys[n].run_cmd) len = (int)sizeof ttys[n].run_cmd - 1;
                for (int i = 0; i < len; i++) ttys[n].run_cmd[i] = cmd[i];
                ttys[n].run_cmd[len] = '\0';
            }
            p = end; continue;
        }
        if (starts(p, "name(")) {                        // name(0xN) nome
            int n = parse_tty_num(p + 5);
            const char *nm = after_paren(p + 5);
            char tmp[TTY_NAME_LEN + 1]; int k = 0;
            while (nm[k] && nm[k] != '\n' && nm[k] != '\r' && k < TTY_NAME_LEN) { tmp[k] = nm[k]; k++; }
            tmp[k] = 0;
            if (n >= 0 && n < TTY_MAX) tty_set_name(n, tmp);
            while (*p && *p != '\n') p++;
            continue;
        }
        if (starts(p, "goto(")) {                        // goto(0xN): terminal inicial
            int n = parse_tty_num(p + 5);
            if (n >= 0 && n < TTY_MAX && ttys[n].active && !ttys[n].killed) current_tty = n;
            while (*p && *p != '\n') p++;
            continue;
        }
        while (*p && *p != '\n') p++;
    }
}

// ----------------------------------------------------------------
// VGA
// ----------------------------------------------------------------
static void vga_save_to(tty_t *t) {
    volatile uint16_t *vga = (volatile uint16_t *)VGA_ADDR;
    for (int i = 0; i < TTY_COLS * TTY_ROWS; i++) t->buf[i] = vga[i];
    // posicao do cursor via portas
    outb(0x3D4, 14); t->cursor_x = inb(0x3D5) << 8;
    outb(0x3D4, 15); t->cursor_x |= inb(0x3D5);
    t->cursor_y = t->cursor_x / TTY_COLS;
    t->cursor_x = t->cursor_x % TTY_COLS;
}

static void vga_restore_from(tty_t *t) {
    volatile uint16_t *vga = (volatile uint16_t *)VGA_ADDR;
    for (int i = 0; i < TTY_COLS * TTY_ROWS; i++) vga[i] = t->buf[i];
    uint16_t pos = (uint16_t)(t->cursor_y * TTY_COLS + t->cursor_x);
    outb(0x3D4, 14); outb(0x3D5, (pos >> 8) & 0xFF);
    outb(0x3D4, 15); outb(0x3D5, pos & 0xFF);
}

// ----------------------------------------------------------------
// API publica
// ----------------------------------------------------------------
void tty_init(void) {
    for (int i = 0; i < TTY_MAX; i++) tty_reset(i);
    current_tty = 0;

    const uint8_t *data; uint32_t size; void *rel;
    if (vfs_load(TTY_CONFIG, &data, &size, &rel) < 0) return;
    parse_tty_var((const char *)data);                   // sempre termina em '\0'
    vfs_release(rel);
}

int tty_current(void) { return current_tty; }

tty_t *tty_get(int n) {
    if (n < 0 || n >= TTY_MAX) return 0;
    return &ttys[n];
}

tty_t *tty_active(void) { return &ttys[current_tty]; }

int tty_exists(int n) { return n >= 0 && n < TTY_MAX && ttys[n].active && !ttys[n].killed; }

int tty_open(int n) {
    if (n >= TTY_MAX) return -1;
    if (n < 0) {
        for (int i = 1; i < TTY_MAX; i++) if (!ttys[i].active && !ttys[i].killed) { n = i; break; }
        if (n < 0) return -1;
    }
    if (ttys[n].killed) return -1;
    if (ttys[n].active) return n;                        // ja esta aberto
    tty_reset(n);
    ttys[n].active = 1;
    return n;
}

int tty_close(int n) {
    if (n < 0 || n >= TTY_MAX || !ttys[n].active) return -1;
    if (n == 0) return -2;
    tty_reset(n);                                        // active = 0 (so o 0 nasce aberto)
    env_free_tty(n);
    return 0;
}

const char *tty_name(int n) {
    static char def[8];
    if (n >= 0 && n < TTY_MAX && ttys[n].name[0]) return ttys[n].name;
    def[0] = 't'; def[1] = 't'; def[2] = 'y';
    int i = 3;
    if (n >= 10) def[i++] = (char)('0' + n / 10);
    def[i++] = (char)('0' + (n < 0 ? 0 : n % 10)); def[i] = 0;
    return def;
}

int tty_set_name(int n, const char *name) {
    if (n < 0 || n >= TTY_MAX) return -1;
    int len = tty_strlen(name);
    if (len > TTY_NAME_LEN) return -1;
    for (int i = 0; i < len; i++) {
        char c = name[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return -1;
    }
    tty_strncpy(ttys[n].name, name, TTY_NAME_LEN + 1);
    return 0;
}

int tty_set_run(int n, const char *cmd) {
    if (n < 0 || n >= TTY_MAX) return -1;
    if (tty_strlen(cmd) >= (int)sizeof ttys[n].run_cmd) return -1;
    tty_strncpy(ttys[n].run_cmd, cmd, (int)sizeof ttys[n].run_cmd);
    return 0;
}

static const char cwd_letters[TTY_CWD_N] = { 'C', 'H' };

void tty_save_cwds(tty_t *t) {
    for (int i = 0; i < TTY_CWD_N; i++) {
        if (!vfs_drive_exists(cwd_letters[i])) continue;
        char tmp[TTY_CWD_LEN];
        if (vfs_getcwd(cwd_letters[i], tmp, sizeof tmp) == 0 && tmp[0]) tty_strncpy(t->cwd[i], tmp, TTY_CWD_LEN);
    }
}

void tty_restore_cwds(const tty_t *t) {
    for (int i = 0; i < TTY_CWD_N; i++) {
        if (!vfs_drive_exists(cwd_letters[i])) continue;
        char p[TTY_CWD_LEN + 3];
        p[0] = cwd_letters[i]; p[1] = ':';
        tty_strncpy(p + 2, t->cwd[i][0] ? t->cwd[i] : "/", TTY_CWD_LEN + 1);
        if (vfs_chdir(p) < 0) { p[2] = '/'; p[3] = 0; vfs_chdir(p); }   // a pasta sumiu: volta pra raiz
    }
}

// Escreve o numero como 0xN (N em hexa)
static int put_hex(char *d, int n) {
    static const char h[] = "0123456789ABCDEF";
    d[0] = '0'; d[1] = 'x'; d[2] = h[n & 15];
    return 3;
}

int tty_save_config(void) {
    char *buf = (char *)kmalloc(TTY_MAX * 300 + 128);
    if (!buf) return VFS_ENOMEM;
    uint32_t n = 0;
    #define EMIT(s) do { const char *e_ = (s); while (*e_) buf[n++] = *e_++; } while (0)
    EMIT("# FreeRootSDOS - terminais (gerado por \"tty save\")\n");
    for (int i = 0; i < TTY_MAX; i++) {
        tty_t *t = &ttys[i];
        int open_ = (i > 0 && t->active && !t->killed);
        if (open_)     { EMIT("start("); n += (uint32_t)put_hex(buf + n, i); EMIT(")\n"); }
        if (t->killed) { EMIT("kill(");  n += (uint32_t)put_hex(buf + n, i); EMIT(")\n"); }
        if (t->name[0] && (t->active || i == 0)) { EMIT("name("); n += (uint32_t)put_hex(buf + n, i); EMIT(") "); EMIT(t->name); EMIT("\n"); }
        if (t->run_cmd[0] && (t->active || i == 0)) { EMIT("run("); n += (uint32_t)put_hex(buf + n, i); EMIT(") "); EMIT(t->run_cmd); EMIT("\n"); }
    }
    EMIT("end\n");
    #undef EMIT
    vfs_mkdir("C:/.VAR");
    int rc = vfs_save(TTY_CONFIG, buf, n);
    kfree(buf);
    return rc;
}

void tty_save(void) {
    vga_save_to(&ttys[current_tty]);
    ttys[current_tty].fg = terminal_get_fg();
    ttys[current_tty].bg = terminal_get_bg();
}

void tty_restore(int n) {
    vga_restore_from(&ttys[n]);
    terminal_set_fg(ttys[n].fg);
    terminal_set_bg(ttys[n].bg);
}

int tty_switch(int n) {
    if (n < 0 || n >= TTY_MAX) return -1;
    if (!ttys[n].active || ttys[n].killed) return -1;
    if (n == current_tty) return 0;
    tty_save();
    current_tty = n;
    tty_restore(n);
    return 0;
}

int tty_first_start(int n) {
    if (n < 0 || n >= TTY_MAX) return 0;
    if (ttys[n].started) return 0;
    ttys[n].started = 1;
    return 1;
}

int tty_run_init(int n) {
    if (!tty_first_start(n)) return 0;  // so executa na primeira vez
    return ttys[n].run_cmd[0] != 0;     // o shell executa tty_get(n)->run_cmd
}
