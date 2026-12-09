// shell.c - FreeRootSDOS shell principal
#include "script.h"
#include "gzcmd.h"
#include "tarcmd.h"
#include "zipcmd.h"
#include "usbcmd.h"
#include "power.h"
#include "multicmd.h"
#include "envcmd.h"
#include "ttycmd.h"
#include "pipecmd.h"
#include "textcmd.h"
#include "filecmd.h"
#include "terminal.h"
#include "keyboard.h"
#include "shell.h"
#include "io.h"
#include "idt.h"
#include "kmalloc.h"
#include "fs.h"
#include "fs_disk.h"
#include "programs.h"
#include "tty.h"
#include "env.h"
#include "netdev.h"
#include "net.h"
#include "arp.h"
#include "ip.h"
#include "icmp.h"
#include "dns.h"
#include "tcp.h"
#include "bmp.h"
#include "netcmd.h"
#include "vfs.h"
#include <stddef.h>

// Protótipo para parse_and_execute (necessário para run_script)
void parse_and_execute(char *line);

// ----------------------------------------------------------------
// Utilitários de string
// ----------------------------------------------------------------
static char to_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

static int strcmpi(const char *a, const char *b) {
    while (*a && *b && to_lower(*a) == to_lower(*b)) { a++; b++; }
    return to_lower(*a) - to_lower(*b);
}

static const char *strchr(const char *s, int c) {
    while (*s && *s != (char)c) s++;
    return (*s == (char)c) ? s : 0;
}

static const char *startswith(const char *s, const char *p) {
    while (*p) if (to_lower(*s++) != to_lower(*p++)) return 0;
    return s;
}

static int hexdigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void print_dec2(unsigned int n) {
    terminal_putchar('0' + (n / 10) % 10);
    terminal_putchar('0' + (n % 10));
}

static void print_uint(uint32_t n) {
    char buf[12]; int i = 0;
    if (!n) { terminal_putchar('0'); return; }
    while (n) { buf[i++] = '0' + n % 10; n /= 10; }
    while (i--) terminal_putchar(buf[i]);
}

static void print_hex_byte(uint8_t b) {
    const char *h = "0123456789ABCDEF";
    terminal_putchar(h[b >> 4]);
    terminal_putchar(h[b & 0xF]);
}

static void print_kb(uint32_t b) { print_uint(b / 1024); terminal_writestring(" KB"); }

// Divide "arquivo.ext" em name e ext separados
static void split_filename(const char *fname,
                            char *name, int nmax,
                            char *ext,  int emax) {
    // Encontra o último ponto
    int dot = -1, i = 0;
    while (fname[i]) { if (fname[i] == '.') dot = i; i++; }

    int nlen = (dot >= 0) ? dot : i;
    if (nlen >= nmax) nlen = nmax - 1;
    for (int j = 0; j < nlen; j++) name[j] = fname[j];
    name[nlen] = 0;

    if (dot >= 0) {
        int elen = 0;
        for (int j = dot + 1; fname[j] && elen < emax - 1; j++)
            ext[elen++] = fname[j];
        ext[elen] = 0;
    } else {
        ext[0] = 0;
    }
}

// ----------------------------------------------------------------
// Expansão de variáveis de ambiente
// ----------------------------------------------------------------
static void expand_variables(const char *src, char *dst, int dst_len) {
    env_expand(src, dst, dst_len);
}

// ----------------------------------------------------------------
// Histórico de comandos
// ----------------------------------------------------------------
#define HIST_MAX 10
#define HIST_LEN 256
static char hist[HIST_MAX][HIST_LEN];
static int  hist_count = 0, hist_head = 0;

static void hist_push(const char *cmd) {
    if (!cmd[0]) return;
    if (hist_count > 0) {
        int last = (hist_head - 1 + HIST_MAX) % HIST_MAX;
        const char *a = hist[last], *b = cmd;
        int eq = 1;
        while (*a || *b) { if (*a++ != *b++) { eq = 0; break; } }
        if (eq) return;
    }
    int i = 0;
    while (cmd[i] && i < HIST_LEN - 1) { hist[hist_head][i] = cmd[i]; i++; }
    hist[hist_head][i] = '\0';
    hist_head = (hist_head + 1) % HIST_MAX;
    if (hist_count < HIST_MAX) hist_count++;
}

static const char *hist_get(int idx) {
    if (idx < 0 || idx >= hist_count) return 0;
    int slot = (hist_head - 1 - idx + HIST_MAX * 2) % HIST_MAX;
    return hist[slot];
}

// ----------------------------------------------------------------
// Unidades: toda a conversa com disco/disquete/RAM passa pelo vfs.h.
// A unidade ativa fica guardada la dentro (vfs_active / vfs_set_active).
// ----------------------------------------------------------------
static int  tty_switch_pending = -1; // -1 = nenhum

// Mostra "<o que>: <motivo>" quando uma operacao de arquivo falha
static void report_err(const char *what, int code) {
    terminal_writestring(what);
    terminal_writestring(": ");
    terminal_writestring(vfs_strerror(code));
    terminal_putchar('\n');
}

// Pega a proxima palavra de 's' (separada por espacos) e devolve o que sobrou, sem espacos na frente
static const char *next_word(const char *s, char *out, int n) {
    while (*s == ' ') s++;
    int i = 0;
    while (*s && *s != ' ') { if (i < n - 1) out[i++] = *s; s++; }
    out[i] = 0;
    while (*s == ' ') s++;
    return s;
}

// "nome" + "ext" -> "nome.ext" (o wget entrega o nome ja separado)
static void join_name(char *out, int n, const char *name, const char *ext) {
    int i = 0;
    while (name[i] && i < n - 1) { out[i] = name[i]; i++; }
    if (ext && ext[0] && i < n - 1) {
        out[i++] = '.';
        for (int j = 0; ext[j] && i < n - 1; j++) out[i++] = ext[j];
    }
    out[i] = 0;
}

// O wget grava na pasta atual da unidade ativa. Quando o arquivo cabe de uma vez usa
// ns_save; quando vem em pedacos usa o stream (assim nao tem limite de 32 KB).
static int ns_save(const char *name, const char *ext, const char *data, uint32_t size) {
    char p[24];
    join_name(p, sizeof p, name, ext);
    return vfs_save(p, data, size);
}
static int ns_begin(const char *name, const char *ext) {
    char p[24];
    join_name(p, sizeof p, name, ext);
    return vfs_stream_begin(p);
}
static int  ns_append(const char *d, uint32_t len) { return vfs_stream_append((const uint8_t *)d, len); }
static int  ns_end(void)                           { return vfs_stream_end(); }
static void ns_abort(void)                         { vfs_stream_abort(); }
static const net_stream_t drv_stream = { ns_begin, ns_append, ns_end, ns_abort };

// ----------------------------------------------------------------
// RTC (data/hora)
// ----------------------------------------------------------------
static uint8_t bcd_to_bin(uint8_t v) { return (v >> 4) * 10 + (v & 0xF); }
static uint8_t rtc_read(uint8_t reg) { outb(0x70, reg); return inb(0x71); }

// ----------------------------------------------------------------
// Funcao para detectar o nome da CPU no info.
// ----------------------------------------------------------------
extern char _bss_end[];

// Fabricante da CPU via CPUID; 386 e 486 antigos nao tem a instrucao.
static void cpu_name(char *v) {                  // v: 13 bytes
    uint32_t a, b;
    __asm__ volatile("pushfl; pushfl; popl %0; movl %0, %1; xorl $0x200000, %0;"
                     "pushl %0; popfl; pushfl; popl %0; popfl; xorl %1, %0"
                     : "=&r"(a), "=&r"(b));      // o bit 21 do EFLAGS so inverte se tem CPUID
    if (!(a & 0x200000)) { v[0]='3'; v[1]='8'; v[2]='6'; v[3]='/'; v[4]='4'; v[5]='8'; v[6]='6'; v[7]=0; return; }
    uint32_t *w = (uint32_t *)v, ea = 0, eb, ec, ed;
    __asm__ volatile("cpuid" : "+a"(ea), "=b"(eb), "=c"(ec), "=d"(ed));
    w[0] = eb; w[1] = ed; w[2] = ec; v[12] = 0;
}

// ----------------------------------------------------------------
// Reboot / Poweroff
// ----------------------------------------------------------------
static int show_time  = 0;
static int show_drive = 1;

void shell_init(void) {}

void reboot(void) {
    asm volatile ("cli");               // para IRQs para não chegar mais dados do mouse

    // 1. Desabilita o dispositivo auxiliar (mouse) no 8042
    while (inb(0x64) & 0x02);
    outb(0x64, 0xA7);                   // Disable Auxiliary Device

    // 2. Drena o buffer de saída do 8042 (dados pendentes do mouse)
    for (int i = 0; i < 16; i++) {
        if (!(inb(0x64) & 0x01)) break;
        inb(0x60);
    }

    // 3. Restaura o Command Byte do 8042 ao estado de POST:
    //    IRQ1 on (bit0), System flag (bit2), mouse desabilitado (bit5),
    //    scan-code translation on (bit6) — assim o próximo boot acha teclado limpo
    while (inb(0x64) & 0x02);
    outb(0x64, 0x60);                   // Write Command Byte
    while (inb(0x64) & 0x02);
    outb(0x60, 0x65);                   // 0b01100101

    // 4. Pulse na linha de reset da CPU via 8042
    while (inb(0x64) & 0x02);
    outb(0x64, 0xFE);
    while (1) asm volatile ("hlt");
}

static void poweroff(void) {
    power_off();                        // ACPI (PC real) e portas de emulador; so volta se nada funcionou
    terminal_writestring("Nao consegui desligar o PC.\n");
    while (1) asm volatile ("hlt");
}

// ----------------------------------------------------------------
// Leitura de linha com edição (histórico, setas, etc.)
// ----------------------------------------------------------------
static void redraw_from(const char *buf, int from, int len, int cur) {
    for (int i = from; i < len; i++) terminal_putchar(buf[i]);
    terminal_putchar(' ');
    terminal_cursor_left(len - from + 1);
    terminal_cursor_right(cur - from);
}

static int tc_strncmpi(const char *a, const char *b, int n) {
    for (int i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (ca>='a'&&ca<='z') ca-=32; if (cb>='a'&&cb<='z') cb-=32;
        if (!ca && !cb) return 0;
        if (ca != cb) return ca - cb;
    }
    return 0;
}

static void tc_lower(char *dst, const char *src) {
    int i = 0;
    while (src[i] && i < 31) {
        char c = src[i];
        if (c>='A'&&c<='Z') c+=32;
        dst[i] = c; i++;
    }
    dst[i] = 0;
}

// Se 'prefix' tem uma pasta na frente ("docs/ab", "A:/x/ab", "A:ab") separa: o que vem
// depois da ultima '/' ou ':' e o nome parcial, o que vem antes e a pasta onde procurar.
static int tc_split_dir(const char *prefix, char *dir, int dirmax) {
    int skip = 0;
    for (int i = 0; prefix[i]; i++) if (prefix[i] == '/' || prefix[i] == ':') skip = i + 1;
    int n = skip < dirmax - 1 ? skip : dirmax - 1;
    for (int i = 0; i < n; i++) dir[i] = prefix[i];
    dir[n] = 0;
    return skip;
}

typedef struct {
    char (*m)[16];
    int   nm;
    const char *part;
    int   plen;
} tc_ctx_t;

static int tc_cb(const vfs_ent_t *e, void *ud) {
    tc_ctx_t *c = ud;
    if (c->nm >= 16) return 1;
    if (tc_strncmpi(e->name, c->part, c->plen) != 0) return 0;
    tc_lower(c->m[c->nm], e->name);
    c->nm++;
    return 0;
}

// Junta os candidatos de completar (comandos built-in + arquivos da pasta digitada).
// Serve pro terminal de texto (tab_complete) e pro terminal grafico (shell_complete).
// Os candidatos vem so com o nome (sem a pasta); *skipp diz onde o nome parcial comeca no prefixo.
static int tc_collect(const char *prefix, int plen, int is_cmd, char matches[16][16], int *skipp) {
    int nm = 0;
    // Lista de comandos built-in
    static const char *cmds[] = {
        "dir","cd","md","mkdir","rmdir","rd","del","rename","copy","move","write","cat","type","append",
        "clear","help","time","date","reboot","format","env","set","unset","export","tty","exit",
        "drive","drives","vol","balloon","pwd","beep","view","wget","ping","arping","resolve",
        "ifconfig","arp","ntp","edit","poweroff", "bgcolor", "color",
        "hexdump", "calc", "fasm", "midi", "info", "log", "meminfo", "uptime",
        "gzip", "gunzip", "zcat", "tar", "zip", "unzip", "usb",
        "more", "grep", "head", "tail", "wc", "sort", "uniq", "cmp", "diff", "echo", "touch",
        "find", "du", "crc32", "md5sum", "sha256sum", 0
    };

    char dir[40];
    int skip = tc_split_dir(prefix, dir, sizeof dir);
    *skipp = skip;

    // Completa comandos se for a primeira palavra (e nao tem pasta no meio)
    if (is_cmd && skip == 0) {
        for (int i = 0; cmds[i] && nm < 16; i++)
            if (tc_strncmpi(cmds[i], prefix, plen) == 0) {
                tc_lower(matches[nm], cmds[i]); nm++;
            }
    }

    // Completa arquivos/pastas
    tc_ctx_t c = { matches, nm, prefix + skip, plen - skip };
    vfs_listdir(dir, tc_cb, &c);      // dir vazio = pasta atual da unidade ativa
    return c.nm;
}

static void tab_complete(char *buf, int *lenp, int *curp, int maxlen) {
    // Palavra sendo digitada: do último espaço até o cursor
    int ws = *curp;
    while (ws > 0 && buf[ws-1] != ' ') ws--;
    int plen = *curp - ws;
    if (plen >= 31) return;

    char prefix[32]; int pi = 0;
    for (int i = ws; i < *curp; i++) prefix[pi++] = buf[i];
    prefix[pi] = 0;
    int is_cmd = (ws == 0);

    char matches[16][16];
    int skip = 0;
    int nm = tc_collect(prefix, plen, is_cmd, matches, &skip);

    if (nm == 0) return;

    if (nm == 1) {
        // Único match: completa in-place (o candidato vem sem a pasta, entao conta so o nome parcial)
        const char *rest = matches[0] + (plen - skip);
        int rlen = 0; while (rest[rlen]) rlen++;
        int add  = rlen + (is_cmd ? 1 : 0);
        if (*lenp + add >= maxlen) return;
        // Abre espaço no buffer
        for (int i = *lenp; i >= *curp; i--) buf[i + add] = buf[i];
        for (int i = 0; i < rlen; i++) buf[*curp + i] = rest[i];
        if (is_cmd) buf[*curp + rlen] = ' ';
        *lenp += add; *curp += add; buf[*lenp] = 0;
        // Exibe os chars inseridos
        for (int i = *curp - add; i < *curp; i++) terminal_putchar(buf[i]);
        // Re-exibe o restante da linha após o cursor
        for (int i = *curp; i < *lenp; i++) terminal_putchar(buf[i]);
        terminal_cursor_left(*lenp - *curp);
    } else {
        // Múltiplos matches: exibe na linha de baixo e reimprime o buffer
        terminal_putchar('\n');
        for (int i = 0; i < nm; i++) {
            terminal_writestring(matches[i]);
            terminal_putchar(' ');
        }
        terminal_putchar('\n');
        // Reimprime prompt simplificado (só "> ")
        char pathbuf[64];
        vfs_getcwd(0, pathbuf, sizeof(pathbuf));
        if (show_drive) { terminal_putchar(vfs_active()); terminal_putchar(':'); }
        terminal_writestring(pathbuf[0] ? pathbuf : "/");
        terminal_writestring("> ");
        // Reimprime buffer atual e reposiciona cursor
        for (int i = 0; i < *lenp; i++) terminal_putchar(buf[i]);
        terminal_cursor_left(*lenp - *curp);
    }
}

static void readline(char *buf, int maxlen) {
    int len = 0, cur = 0, hist_idx = -1;
    char saved[HIST_LEN]; saved[0] = '\0';
    while (1) {
        int k = getchar();

        if (k == '\n') {
            buf[len] = '\0';
            terminal_putchar('\n');
            return;
        }
        if (k == '\b') {
            if (cur == 0) continue;
            for (int i = cur - 1; i < len - 1; i++) buf[i] = buf[i + 1];
            len--; cur--;
            terminal_cursor_left(1);
            redraw_from(buf, cur, len, cur);
            continue;
        }
	if (k == '\t') {
	    tab_complete(buf, &len, &cur, maxlen);
	    hist_idx = -1;
	    continue;
	}
        if (k == KEY_DEL) {
            if (cur == len) continue;
            for (int i = cur; i < len - 1; i++) buf[i] = buf[i + 1];
            len--;
            redraw_from(buf, cur, len, cur);
            continue;
        }
        if (k == KEY_LEFT) { if (cur > 0) { cur--; terminal_cursor_left(1); } continue; }
        if (k == KEY_RIGHT){ if (cur < len) { cur++; terminal_cursor_right(1); } continue; }
        if (k == KEY_HOME) { terminal_cursor_left(cur); cur = 0; continue; }
        if (k == KEY_END)  { terminal_cursor_right(len - cur); cur = len; continue; }
        // Alt+F1-F8: troca terminal
        if (k >= KEY_ALT_F1 && k <= KEY_ALT_F8) {
            terminal_cursor_left(cur);
            for (int i = 0; i < len; i++) terminal_putchar(' ');
            terminal_cursor_left(len);
            tty_switch_pending = k - KEY_ALT_F1;
            buf[0] = '\0';
            return;
        }
        if (k >= KEY_CTRL_ALT_F1 && k <= KEY_CTRL_ALT_F8) {
            terminal_cursor_left(cur);
            for (int i = 0; i < len; i++) terminal_putchar(' ');
            terminal_cursor_left(len);
            tty_switch_pending = k - KEY_CTRL_ALT_F1 + 8;
            buf[0] = '\0';
            return;
        }
        if (k == KEY_UP || k == KEY_DOWN) {
            if (k == KEY_UP && hist_idx + 1 >= hist_count) continue;
            if (k == KEY_DOWN && hist_idx == -1) continue;
            if (k == KEY_UP && hist_idx == -1) {
                int i = 0;
                while (i < len) { saved[i] = buf[i]; i++; }
                saved[i] = '\0';
            }
            hist_idx += (k == KEY_UP) ? 1 : -1;
            const char *entry = (hist_idx == -1) ? saved : hist_get(hist_idx);
            terminal_cursor_left(cur);
            for (int i = 0; i < len; i++) terminal_putchar(' ');
            terminal_cursor_left(len);
            len = 0;
            while (entry[len] && len < maxlen - 1) { buf[len] = entry[len]; len++; }
            buf[len] = '\0'; cur = len;
            terminal_writestring(buf);
            continue;
        }
        if (k >= ' ' && k <= '~' && len < maxlen - 1) {
            for (int i = len; i > cur; i--) buf[i] = buf[i - 1];
            buf[cur] = (char)k;
            len++; cur++;
            for (int i = cur - 1; i < len; i++) terminal_putchar(buf[i]);
            terminal_cursor_left(len - cur);
        }
    }
}

// ----------------------------------------------------------------
// Funções auxiliares para dir com opções -a -s
// ----------------------------------------------------------------
static int is_hidden(const char *name) {
    return (name[0] == '.');
}

static void print_indent(int depth) {
    for (int i = 0; i < depth; i++) terminal_writestring("  ");
}

// Junta pasta + nome: "" + "a" = "a", "C:" + "a" = "C:a", "C:/x" + "a" = "C:/x/a"
static int path_join(char *out, int n, const char *base, const char *name) {
    int i = 0;
    while (base[i] && i < n - 1) { out[i] = base[i]; i++; }
    if (i > 0 && out[i-1] != '/' && out[i-1] != ':' && i < n - 1) out[i++] = '/';
    int j = 0;
    while (name[j] && i < n - 1) out[i++] = name[j++];
    out[i] = 0;
    return name[j] ? -1 : 0;          // -1 = nao coube
}

typedef struct { int show_hidden; int want_dirs; int count; } dirctx_t;

static int dir_flat_cb(const vfs_ent_t *e, void *ud) {
    dirctx_t *c = ud;
    if (!c->show_hidden && is_hidden(e->name)) return 0;
    if ((e->is_dir != 0) != c->want_dirs) return 0;
    terminal_writestring(e->name);
    if (e->is_dir) terminal_writestring("/\n");
    else { terminal_writestring("  "); print_uint(e->size); terminal_writestring(" bytes\n"); }
    c->count++;
    return 0;
}

#define TREE_MAX   32
#define TREE_DEPTH 8
typedef struct { vfs_ent_t e[TREE_MAX]; int n; int show_hidden; } treebuf_t;

static int tree_cb(const vfs_ent_t *e, void *ud) {
    treebuf_t *t = ud;
    if (!t->show_hidden && is_hidden(e->name)) return 0;
    if (t->n < TREE_MAX) t->e[t->n++] = *e;
    return 0;
}

// Desenha a arvore. A lista de cada pasta vai pra um buffer antes de descer nas subpastas,
// porque a unidade nao aguenta duas listagens ao mesmo tempo.
static void print_tree(const char *path, int depth, int show_hidden) {
    if (depth > TREE_DEPTH) return;
    treebuf_t *tb = (treebuf_t *)kmalloc(sizeof(treebuf_t));
    if (!tb) return;
    tb->n = 0; tb->show_hidden = show_hidden;
    if (vfs_listdir(path, tree_cb, tb) < 0) { kfree(tb); return; }
    for (int i = 0; i < tb->n; i++) {
        if (!tb->e[i].is_dir) continue;
        print_indent(depth);
        terminal_writestring(tb->e[i].name);
        terminal_writestring("/\n");
        char sub[160];
        if (path_join(sub, sizeof sub, path, tb->e[i].name) == 0)
            print_tree(sub, depth + 1, show_hidden);
    }
    for (int i = 0; i < tb->n; i++) {
        if (tb->e[i].is_dir) continue;
        print_indent(depth);
        terminal_writestring(tb->e[i].name);
        terminal_putchar('\n');
    }
    kfree(tb);
}

// Comando dir com opções estilo Unix: -a (ocultos), -s (árvore). Aceita "dir A:/pasta".
static void cmd_dir(const char *arg) {
    int show_hidden = 0;
    int tree_mode = 0;
    char dirname[128]; dirname[0] = 0;

    while (arg && *arg) {
        char tok[128];
        arg = next_word(arg, tok, sizeof tok);
        if (tok[0] == '-') {
            for (int j = 1; tok[j]; j++) {
                if (tok[j] == 'a' || tok[j] == 'A') show_hidden = 1;
                if (tok[j] == 's' || tok[j] == 'S') tree_mode = 1;
            }
        } else if (tok[0]) {
            int k = 0; while (tok[k]) { dirname[k] = tok[k]; k++; } dirname[k] = 0;
        }
    }

    if (tree_mode) {
        char cwd[64];
        if (dirname[0]) { terminal_writestring(dirname); terminal_writestring(":\n"); }
        else if (vfs_getcwd(0, cwd, sizeof cwd) == 0 && cwd[1]) { terminal_writestring(cwd); terminal_writestring(":\n"); }
        else terminal_writestring("Raiz:\n");
        vfs_ent_t probe;
        if (dirname[0] && vfs_stat(dirname, &probe) == 0 && !probe.is_dir) { terminal_writestring("Isso nao e uma pasta.\n"); return; }
        print_tree(dirname, 1, show_hidden);
        return;
    }

    if (dirname[0]) { terminal_writestring(dirname); terminal_writestring(":\n"); }
    dirctx_t c = { show_hidden, 1, 0 };
    int rc = vfs_listdir(dirname, dir_flat_cb, &c);
    if (rc < 0) { report_err("dir", rc); return; }
    c.want_dirs = 0;
    vfs_listdir(dirname, dir_flat_cb, &c);
    if (c.count == 0) terminal_writestring("Vazio.\n");
}

// ----------------------------------------------------------------
// Comandos do sistema de arquivos (write, cat, del, rename, append, copy, move, format)
// Todos aceitam caminhos como "docs/a.txt", "/a.txt", "A:/a.txt" ou "H:a.txt".
// ----------------------------------------------------------------
static void cmd_write(const char *arg) {
    char path[128];
    const char *content = next_word(arg, path, sizeof path);
    if (!path[0]) { terminal_writestring("Uso: write <arquivo> [texto]\n"); return; }
    uint32_t size = 0;
    while (content[size]) size++;
    int ret = vfs_save(path, content, size);
    if (ret == 0) terminal_writestring("Arquivo salvo.\n");
    else report_err("write", ret);
}

static void cmd_cat(const char *arg) {
    char path[128];
    next_word(arg, path, sizeof path);
    if (!path[0]) {
        uint32_t plen; const uint8_t *pin = pipe_stdin(&plen);     // "cmd | cat" repassa a entrada
        if (pin) { terminal_writestring((const char *)pin); return; }
        terminal_writestring("Uso: cat <arquivo>\n");
        return;
    }
    const uint8_t *data; uint32_t size; void *rel;
    int rc = vfs_load(path, &data, &size, &rel);
    if (rc < 0) { report_err("cat", rc); return; }
    if (size == 0) terminal_writestring("(arquivo vazio)\n");
    else { terminal_writestring((const char *)data); terminal_putchar('\n'); }
    vfs_release(rel);
}

static void cmd_rename(const char *arg) {
    char a[128], b[128];
    const char *rest = next_word(arg, a, sizeof a);
    next_word(rest, b, sizeof b);
    if (!a[0] || !b[0]) { terminal_writestring("Uso: rename <antigo> <novo>\n"); return; }
    int ret = vfs_rename(a, b);
    if (ret == 0) terminal_writestring("Renomeado.\n");
    else report_err("rename", ret);
}

static void cmd_append(const char *arg) {
    char path[128];
    const char *add = next_word(arg, path, sizeof path);
    if (!path[0] || !add[0]) { terminal_writestring("Uso: append <arquivo> <texto>\n"); return; }

    const uint8_t *cur = 0; uint32_t cur_len = 0; void *rel = 0;
    int rc = vfs_load(path, &cur, &cur_len, &rel);
    if (rc == VFS_ENOENT) { cur = 0; cur_len = 0; rel = 0; }       // arquivo novo, tudo bem
    else if (rc < 0) { report_err("append", rc); return; }

    uint32_t add_len = 0; while (add[add_len]) add_len++;
    uint32_t new_len = cur_len + (cur_len ? 1 : 0) + add_len;
    char *buf = (char*)kmalloc(new_len + 1);
    if (!buf) { vfs_release(rel); terminal_writestring("Sem memoria.\n"); return; }
    uint32_t pos = 0;
    for (uint32_t j = 0; j < cur_len; j++) buf[pos++] = (char)cur[j];
    if (cur_len) buf[pos++] = '\n';
    for (uint32_t j = 0; j < add_len; j++) buf[pos++] = add[j];
    buf[pos] = '\0';
    vfs_release(rel);                       // so agora: 'cur' ainda era usado acima
    int ret = vfs_save(path, buf, new_len);
    kfree(buf);
    if (ret == 0) terminal_writestring("Linha adicionada.\n");
    else report_err("append", ret);
}

// format [X:]  (sem letra = unidade ativa)
static void cmd_format(const char *arg) {
    char w[16]; char drv = 0;
    if (arg) {
        next_word(arg, w, sizeof w);
        if (w[0] && w[1] == ':' && !w[2]) drv = (w[0] >= 'a' && w[0] <= 'z') ? w[0] - 32 : w[0];
        else if (w[0]) { terminal_writestring("Uso: format [X:]\n"); return; }
    }
    if (!drv) drv = vfs_active();
    int rc = vfs_format(drv);
    if (rc == 0) { terminal_putchar(drv); terminal_writestring(": formatado.\n"); }
    else report_err("format", rc);
}

// Mostra a lista de unidades com tipo e espaco (vol X: mostra so uma)
static void show_drive_line(char letter) {
    terminal_putchar(letter); terminal_writestring(":  ");
    terminal_writestring(vfs_drive_desc(letter));
    vfs_info_t in;
    int rc = vfs_info(letter, &in);
    if (rc == 0) {
        terminal_writestring("  ");
        terminal_writestring(in.fstype);
        terminal_writestring("  ");
        print_uint(in.free_kb); terminal_writestring(" KB livres de ");
        print_uint(in.total_kb); terminal_writestring(" KB");
        if (in.label[0]) { terminal_writestring("  [");  terminal_writestring(in.label); terminal_putchar(']'); }
    } else {
        terminal_writestring("  ("); terminal_writestring(vfs_strerror(rc)); terminal_putchar(')');
    }
    if (letter == vfs_active()) terminal_writestring("  <- ativa");
    terminal_putchar('\n');
}

static void cmd_drives(const char *arg) {
    char w[16];
    if (arg) next_word(arg, w, sizeof w); else w[0] = 0;
    if (w[0]) {
        char l = (w[0] >= 'a' && w[0] <= 'z') ? w[0] - 32 : w[0];
        if (!vfs_drive_exists(l)) { report_err("vol", VFS_ENODRIVE); return; }
        show_drive_line(l);
        return;
    }
    for (int i = 0; i < vfs_drive_count(); i++) show_drive_line(vfs_drive_letter(i));
}

// "C:" -> troca a unidade ativa
static void cmd_switch_drive(char letter) {
    if (letter >= 'a' && letter <= 'z') letter -= 32;
    int rc = vfs_set_active(letter);
    if (rc < 0) { report_err("unidade", rc); return; }
    terminal_putchar(letter); terminal_writestring(": ");
    terminal_writestring(vfs_drive_desc(letter));
    terminal_putchar('\n');
}

// ----------------------------------------------------------------
// Funções auxiliares para scripts .cha e binários .bin
// ----------------------------------------------------------------
// Monta "caminho.ext" a partir do que foi digitado: sem extensao ganha a padrao ('.cha'/'.bin');
// com outra extensao diferente, nao e com a gente (devolve 0).
static int with_ext(const char *word, const char *want, char *out, int n) {
    int i = 0;
    while (word[i] && word[i] != ' ' && i < n - 8) { out[i] = word[i]; i++; }
    out[i] = 0;
    int dot = -1;
    for (int k = 0; k < i; k++) {
        if (out[k] == '.') dot = k;
        if (out[k] == '/' || out[k] == ':') dot = -1;      // ponto de uma pasta nao conta
    }
    if (dot < 0) {
        if (i == 0) return 0;
        out[i++] = '.';
        for (int k = 0; want[k]; k++) out[i++] = want[k];
        out[i] = 0;
        return 1;
    }
    return strcmpi(out + dot + 1, want) == 0;
}

static char *load_script(const char *name) {
    char path[128];
    if (!with_ext(name, "cha", path, sizeof path)) return NULL;
    const uint8_t *data; uint32_t size; void *rel;
    if (vfs_load(path, &data, &size, &rel) < 0) return NULL;
    char *copy = (char*)kmalloc(size + 1);
    if (copy) {
        for (uint32_t i = 0; i < size; i++) copy[i] = (char)data[i];
        copy[size] = 0;
    }
    vfs_release(rel);
    return copy;
}

// O motor (rotulos, goto, if, argumentos...) fica em script.c; aqui so liga ele a shell
static void run_script(const char *script, const char *args) {
    script_run(script, args, parse_and_execute);
}

static int execute_binary(const char *name) {
    char path[128];
    if (!with_ext(name, "bin", path, sizeof path)) return 0;
    const uint8_t *data; uint32_t size; void *rel;
    if (vfs_load(path, &data, &size, &rel) < 0) return 0;
    if (size == 0) { vfs_release(rel); return 0; }
    if (size > 0x60000) {                       // 0x20000 + 384 KB ainda fica abaixo da memoria de video
        vfs_release(rel);
        terminal_writestring("Programa grande demais.\n");
        return 1;
    }
    uint8_t *dest = (uint8_t*)0x20000;
    for (uint32_t i = 0; i < size; i++) dest[i] = data[i];
    vfs_release(rel);
    terminal_writestring("Executando...\n");
    asm volatile ("mov $0x20000, %%eax\n\t" "call *%%eax" : :
                  : "eax", "ecx", "edx", "ebx", "esi", "edi", "cc", "memory");
    terminal_writestring("\nPrograma finalizado.\n");
    return 1;
}

// ----------------------------------------------------------------
// Execução de um comando individual (sem ';')
// ----------------------------------------------------------------
static int execute_command(const char *cmd) {
    if (!cmd || !cmd[0]) return 1;

    // Troca de drive
    if (cmd[0] && cmd[1] == ':' && !cmd[2] &&
        ((cmd[0] >= 'a' && cmd[0] <= 'z') || (cmd[0] >= 'A' && cmd[0] <= 'Z'))) {
        cmd_switch_drive(cmd[0]);
        return 1;
    }

    // Comandos básicos
    if (strcmpi(cmd, "clear") == 0) {
        terminal_clear();
        return 1;
    }
    if (strcmpi(cmd, "reboot") == 0) { terminal_writestring("Reiniciando...\n"); reboot(); return 1; }
    if (strcmpi(cmd, "poweroff") == 0) { terminal_writestring("Desligando...\n"); poweroff(); return 1; }
    if (strcmpi(cmd, "info") == 0) {
        char cpu[13];
        cpu_name(cpu);
        terminal_writestring("FreeRootSDOS v0.8 Pulsar, compilado em " __DATE__ " " __TIME__ "\n");
        terminal_writestring("CPU:     "); terminal_writestring(cpu); terminal_putchar('\n');
        terminal_writestring("Modo:    x86 32 bits, protegido plano, sem paginacao\n");
        terminal_writestring("Kernel:  "); print_kb((uint32_t)_bss_end - 0x10000);
        terminal_writestring(" a partir de 0x10000\n");
        return 1;
    }
    if (strcmpi(cmd, "date") == 0) {
        uint8_t sec = bcd_to_bin(rtc_read(0x00));
        uint8_t min = bcd_to_bin(rtc_read(0x02));
        uint8_t hr  = bcd_to_bin(rtc_read(0x04));
        uint8_t day = bcd_to_bin(rtc_read(0x07));
        uint8_t mon = bcd_to_bin(rtc_read(0x08));
        uint8_t yr  = bcd_to_bin(rtc_read(0x09));
        print_dec2(day); terminal_putchar('/');
        print_dec2(mon); terminal_putchar('/');
        terminal_writestring("20");
        print_dec2(yr); terminal_writestring("  ");
        print_dec2(hr); terminal_putchar(':');
        print_dec2(min); terminal_putchar(':');
        print_dec2(sec); terminal_putchar('\n');
        return 1;
    }
    if (strcmpi(cmd, "uptime") == 0) {
        uint32_t s = timer_get_ticks() / 1000;
        terminal_writestring("Uptime: ");
        print_dec2(s / 3600); terminal_putchar(':');
        print_dec2((s % 3600) / 60); terminal_putchar(':');
        print_dec2(s % 60); terminal_putchar('\n');
        return 1;
    }
    if (startswith(cmd, "sleep ")) {
        const char *a = startswith(cmd, "sleep ");
        uint32_t ms = 0;
        while (*a >= '0' && *a <= '9') ms = ms * 10 + (*a++ - '0');
        if (!ms || *a) terminal_writestring("Uso: sleep <ms>\n");
        else { timer_sleep(ms); terminal_writestring("Pronto.\n"); }
        return 1;
    }
    if (strcmpi(cmd, "time") == 0) {
        show_time ^= 1;
        terminal_writestring(show_time ? "Hora ativada.\n" : "Hora desativada.\n");
        return 1;
    }
    if (strcmpi(cmd, "drive") == 0) {
        show_drive ^= 1;
        terminal_writestring(show_drive ? "Unidade ativada.\n" : "Unidade desativada.\n");
        return 1;
    }
    // log
    if (startswith(cmd, "log:")) {
        const char *arg = cmd + 4;
        int cor = hexdigit(arg[0]);
        if (cor >= 0) {
            const char *text = arg + 1;
            while (*text == ' ') text++;
            uint8_t old = terminal_get_fg();
            terminal_set_fg((uint8_t)cor);
            terminal_writestring(text);
            terminal_putchar('\n');
            terminal_set_fg(old);
        } else {
            terminal_writestring(arg);
            terminal_putchar('\n');
        }
        return 1;
    }
    if (startswith(cmd, "log ")) {
        terminal_writestring(startswith(cmd, "log "));
        terminal_putchar('\n');
        return 1;
    }
    // cores
    if (startswith(cmd, "color ")) {
        const char *a = startswith(cmd, "color ");
        int v = hexdigit(a[0]);
        if (v < 0 || a[1]) terminal_writestring("Uso: color <0-F>\n");
        else { terminal_set_fg((uint8_t)v); terminal_writestring("Cor alterada.\n"); }
        return 1;
    }
    if (startswith(cmd, "bgcolor ")) {
        const char *a = startswith(cmd, "bgcolor ");
        int v = hexdigit(a[0]);
        if (v < 0 || a[1]) terminal_writestring("Uso: bgcolor <0-F>\n");
	else { terminal_set_bg((uint8_t)v); terminal_clear(); terminal_writestring("Cor alterada.\n"); }
        return 1;
    }
    if (strcmpi(cmd, "meminfo") == 0) {
        uint32_t total = kmalloc_total(), free = kmalloc_free();   // heap dimensionado pela RAM
        if (free > total) free = total;
        terminal_writestring("Heap total: "); print_kb(total); terminal_putchar('\n');
        terminal_writestring("Heap usado: "); print_kb(total - free); terminal_putchar('\n');
        terminal_writestring("Heap livre: "); print_kb(free); terminal_putchar('\n');
        vfs_info_t di;
        if (vfs_info('C', &di) == 0) {
            terminal_writestring("Disco C: total "); print_uint(di.total_kb); terminal_writestring(" KB, usado ");
            print_uint(di.total_kb - di.free_kb); terminal_writestring(" KB, livre ");
            print_uint(di.free_kb); terminal_writestring(" KB\n");
        }
        if (vfs_info('H', &di) == 0) {
            terminal_writestring("RAM H:  total "); print_uint(di.total_kb); terminal_writestring(" KB, usado ");
            print_uint(di.total_kb - di.free_kb); terminal_writestring(" KB, livre ");
            print_uint(di.free_kb); terminal_writestring(" KB\n");
        }
        return 1;
    }

    // Comando clássicos com opções estilo Unix
    if (strcmpi(cmd, "dir") == 0)       { cmd_dir(0); return 1; }
    if (startswith(cmd, "dir "))         { cmd_dir(startswith(cmd, "dir ")); return 1; }
    if (startswith(cmd, "dir -"))        { cmd_dir(startswith(cmd, "dir ")); return 1; }
    if (env_shell_command(cmd)) return 1;         // set, export, unset, env e NOME=valor
    if (tty_shell_command(cmd)) return 1;         // tty e exit
    if (multi_shell_command(cmd)) return 1;       // del, md, rmdir, copy, move (varios args + curingas)
    if (strcmpi(cmd, "drives") == 0) { cmd_drives(0); return 1; }
    if (startswith(cmd, "vol"))      { const char *a = startswith(cmd, "vol"); if (!*a || *a == ' ') { cmd_drives(a); return 1; } }
    if (strcmpi(cmd, "pwd") == 0) {
        char pb[64];
        vfs_getcwd(0, pb, sizeof(pb));
        terminal_putchar(vfs_active()); terminal_putchar(':');
        terminal_writestring(pb[0] ? pb : "/");
        terminal_putchar('\n');
        return 1;
    }
    if (startswith(cmd, "view ")) {
        const char *fname = cmd + 5;            // pula "view "
        while (*fname == ' ') fname++;          // tolera espaços extras

        if (*fname == '\0') {
            terminal_writestring("Qual imagem deve ser aberta? Tente: view photo.bmp\n");
            return 1;
        }

        char bpath[128];
        next_word(fname, bpath, sizeof bpath);

        terminal_writestring("Abrindo a imagem... aperte qualquer tecla para sair.\n");
        int rc = bmp_view(bpath);

        if (rc == BMP_OK) return 1;             // a propria bmp_view volta ao modo de onde veio

        if (rc == BMP_ERR_NOFILE)           terminal_writestring("Arquivo nao encontrado.\n");
        else if (rc == BMP_ERR_NOT_BMP)     terminal_writestring("Hmm, isso nao parece ser um arquivo BMP.\n");
        else if (rc == BMP_ERR_UNSUPPORTED) terminal_writestring("Nao foi possivel abrir o arquivo BMP.\n");
        else if (rc == BMP_ERR_BAD_SIZE)    terminal_writestring("Essa imagem tem um tamanho estranho, eu nao posso abri-la.\n");
        return 1;
    }
    if (strcmpi(cmd, "cd") == 0) {                 // sem argumento: mostra onde estamos
        char pb[64]; vfs_getcwd(0, pb, sizeof(pb));
        terminal_putchar(vfs_active()); terminal_putchar(':');
        terminal_writestring(pb[0] ? pb : "/"); terminal_putchar('\n');
        return 1;
    }
    if (startswith(cmd, "cd ") || strcmpi(cmd, "cd..") == 0) {
        char path[128];
        if (strcmpi(cmd, "cd..") == 0) { path[0] = '.'; path[1] = '.'; path[2] = 0; }
        else next_word(startswith(cmd, "cd "), path, sizeof path);
        if (path[0]) { int rc = vfs_chdir(path); if (rc < 0) report_err("cd", rc); }
        return 1;
    }
    if (startswith(cmd, "write ")) { cmd_write(startswith(cmd, "write ")); return 1; }
    if (startswith(cmd, "cat "))   { cmd_cat(startswith(cmd, "cat ")); return 1; }
    if (startswith(cmd, "type "))  { cmd_cat(startswith(cmd, "type ")); return 1; }
    if (startswith(cmd, "rename ")){ cmd_rename(startswith(cmd, "rename ")); return 1; }
    if (startswith(cmd, "append ")) { cmd_append(startswith(cmd, "append ")); return 1; }
    if (strcmpi(cmd, "format") == 0 || startswith(cmd, "format ")) {
        cmd_format(startswith(cmd, "format "));
        return 1;
    }

    // Help
    if (strcmpi(cmd, "help") == 0 || startswith(cmd, "help ")) {
        const char *arg = cmd[4] ? cmd + 5 : "1";
        while (*arg == ' ') arg++;
        if (*arg == '2') {
            terminal_writestring("Comandos (2/6):\n");
            terminal_writestring("  dir [-a][-s] [pasta] - lista (a=ocultos, s=arvore)\n");
            terminal_writestring("  md/rmdir <pasta>... - cria / remove (com tudo dentro)\n");
            terminal_writestring("  cd <pasta>       - navega (aceita A:/x, .. e /)\n");
            terminal_writestring("  write <arq> [txt]\n");
            terminal_writestring("  cat <arq>        - mostra conteudo\n");
            terminal_writestring("  append <arq> <txt>\n");
            terminal_writestring("  copy/move [-vqn] <orig>... <dest> - aceita * ? e pastas\n");
            terminal_writestring("  del [-vqf] <alvo>... - arquivos e pastas vazias, aceita *.TXT\n");
            terminal_writestring("  rename <old> <new>\n");
            terminal_writestring("  format [X:]      - formata a unidade\n");
            terminal_writestring("  c: / a: / h:     - troca de unidade (help 4)\n");
            terminal_writestring("  edit <arq>       - editor de texto\n");
            terminal_writestring("  hexdump <arq>    - editor hexadecimal\n");
            terminal_writestring("  calc <expr>      - calculadora\n");
            terminal_writestring("  fasm <arq.asm>   - monta e gera .bin\n");
            terminal_writestring("  midi <arq.mid>   - reproduz musica MIDI\n");
        } else if (*arg == '3') {
            terminal_writestring("Rede e compactacao (3/6):\n");
            terminal_writestring("  view <imagem.bmp> - visualizador BMP (320x200 216 cores)\n");
            terminal_writestring("  wget <url>        - baixa arquivo HTTP e salva no disco\n");
            terminal_writestring("  gzip [-1..-9] <f> - comprime um arquivo (.gz)\n");
            terminal_writestring("  gunzip <f.gz>     - descomprime um .gz\n");
            terminal_writestring("  zcat <f.gz>       - mostra um .gz sem descomprimir pro disco\n");
            terminal_writestring("  tar c|t|x <arq>   - cria, lista ou extrai .tar / .tgz\n");
            terminal_writestring("  zip <arq.zip> ... - cria um .zip   (unzip [-l] <arq.zip> [pasta])\n");
            terminal_writestring("  ping <host|ip>    - ICMP echo (4 pacotes)\n");
            terminal_writestring("  resolve <host>    - consulta DNS (mostra IP)\n");
            terminal_writestring("  arping <ip>       - resolucao ARP (IP -> MAC)\n");
            terminal_writestring("  arp               - mostra tabela ARP\n");
            terminal_writestring("  ifconfig          - exibe configuracao de rede\n");
            terminal_writestring("  tcptest           - teste TCP (conecta e faz GET)\n");
            terminal_writestring("  beep              - toca nota no PC Speaker\n");
        } else if (*arg == '4') {
            terminal_writestring("Unidades (4/6):\n");
            terminal_writestring("  A:  disquete (FAT12, troca de disco automatica)\n");
            terminal_writestring("  C:  disco do sistema (persistente)\n");
            terminal_writestring("  H:  memoria RAM (some ao reiniciar)\n");
            terminal_writestring("  B:  segundo disquete (so se o PC tiver um segundo drive)\n");
            terminal_writestring("  format A:        - formatacao rapida do disquete (apaga tudo)\n");
            terminal_writestring("Caminhos usam barra normal: A:/docs/a.txt, C:leia.txt, /raiz.txt\n");
            terminal_writestring("  X:               - muda a unidade ativa\n");
            terminal_writestring("  drives / vol [X:]- lista unidades e espaco livre\n");
            terminal_writestring("  cd A:/docs       - muda a pasta do A: sem trocar de unidade\n");
            terminal_writestring("  copy a.txt A:/   - copia entre unidades (move tambem)\n");
            terminal_writestring("  type <arq>       - igual a cat\n");
        } else if (*arg == '5') {
            terminal_writestring("Texto, pipes e arquivos (5/6):\n");
            terminal_writestring("  cmd | cmd         - pipe: a saida de um vira a entrada do outro\n");
            terminal_writestring("  cmd > arq         - grava a saida num arquivo (>> acrescenta)\n");
            terminal_writestring("  more [-n N] [arq] - mostra um texto pagina por pagina\n");
            terminal_writestring("  grep [-invclr] padrao [arq...] - procura texto (. * ^ $)\n");
            terminal_writestring("  head/tail [-n N] [arq]  - primeiras / ultimas linhas\n");
            terminal_writestring("  wc [-lwc] [arq...]      - conta linhas, palavras e bytes\n");
            terminal_writestring("  sort [-rnuf] [arq]      - ordena; uniq [-cd] tira repetidas\n");
            terminal_writestring("  cmp a b / diff a b      - compara dois arquivos\n");
            terminal_writestring("  find [pasta] [-name p] [-type f|d]  - procura arquivos\n");
            terminal_writestring("  du [pasta]              - espaco usado\n");
            terminal_writestring("  crc32 / md5sum / sha256sum <arq...> - somas de verificacao\n");
            terminal_writestring("  echo [-n] texto / touch <arq...>\n");
        } else if (*arg == '6') {
            terminal_writestring("Variaveis e terminais (6/6):\n");
            terminal_writestring("  NOME=valor        - variavel local (so deste terminal)\n");
            terminal_writestring("  set [-g] NOME=v   - o mesmo; -g = global. \"set\" lista tudo\n");
            terminal_writestring("  export NOME[=v]   - global (vale em todos os terminais)\n");
            terminal_writestring("  unset [-g] NOME.. - apaga (aceita * e ?)\n");
            terminal_writestring("  env [-g|-l|-a] [padrao]  - lista; env save | load | clear\n");
            terminal_writestring("  $NOME  ${NOME}  ${NOME:-padrao}  ${#NOME}   (\\$ = cifrao)\n");
            terminal_writestring("  embutidas: $PWD $DRIVE $TTY $TTYNAME\n");
            terminal_writestring("  globais ficam em C:/.VAR/ENV.VAR (env save grava)\n");
            terminal_writestring("  tty [list]        - mostra os terminais (* = atual)\n");
            terminal_writestring("  tty new [N]       - abre um terminal e vai pra ele\n");
            terminal_writestring("  tty switch N      - troca (Alt+F1..F8 tambem)\n");
            terminal_writestring("  tty kill N        - fecha o terminal N\n");
            terminal_writestring("  tty name [N] nome - da nome ao terminal\n");
            terminal_writestring("  tty run N cmd     - roda cmd na 1a abertura do terminal N\n");
            terminal_writestring("  tty save          - grava a configuracao (C:/.VAR/TTY.VAR)\n");
            terminal_writestring("  exit              - fecha este terminal (volta pro 0)\n");
            terminal_writestring("  profile: C:/.VAR/PROFILE.CHA e TTYn.CHA rodam ao abrir o terminal\n");
        } else {
            terminal_writestring("Comandos (1/6):\n");
            terminal_writestring("  help [2|3|4|5|6] - ajuda (paginas 1 a 6)\n");
            terminal_writestring("  clear            - limpa tela\n");
            terminal_writestring("  reboot/poweroff\n");
            terminal_writestring("  info             - sobre o sistema\n");
            terminal_writestring("  date / uptime\n");
            terminal_writestring("  sleep <ms>\n");
            terminal_writestring("  time             - hora no prompt\n");
            terminal_writestring("  drive            - unidade no prompt\n");
            terminal_writestring("  log <txt>\n");
            terminal_writestring("  log:<X> <txt>    - cor X (0-F)\n");
            terminal_writestring("  color/bgcolor <0-F>\n");
            terminal_writestring("  meminfo\n");
            terminal_writestring("  arquivo          - executa .bin ou .cha\n");
            terminal_writestring("  balloon          - inicia a interface grafica\n");
        }
        return 1;
    }

    // Programas externos (edit, hexdump, calc)
    if (prog_run(cmd, vfs_active())) return 1;

    // Binário .bin
    if (execute_binary(cmd)) return 1;

    // ---------------------------------------------------------------------------------
    // Recursos de rede
    net_set_save(ns_save);
    net_set_save_stream(&drv_stream);   // com isso o wget nao tem mais limite de 32 KB
    if (net_shell_command(cmd)) return 1;
    if (gz_shell_command(cmd)) return 1;
    if (tar_shell_command(cmd)) return 1;
    if (zip_shell_command(cmd)) return 1;
    if (usb_shell_command(cmd)) return 1;
    if (text_shell_command(cmd)) return 1;
    if (file_shell_command(cmd)) return 1;
    // Comando arp
    if (strcmpi(cmd, "arp") == 0) {
        arp_print_table();
        return 1;
    }
    // Comando resolve
    if (startswith(cmd, "resolve ")) {
        const char *host = startswith(cmd, "resolve ");
        uint8_t ip[4];
        terminal_writestring("Resolvendo... ");
        if (dns_resolve(host, ip, 3000)) {
            for (int j = 0; j < 4; j++) {
                uint8_t b = ip[j];
                if (b >= 100) terminal_putchar('0' + b/100);
                if (b >= 10)  terminal_putchar('0' + (b/10)%10);
                terminal_putchar('0' + b%10);
                if (j < 3) terminal_putchar('.');
            }
            terminal_putchar('\n');
        } else {
            terminal_writestring("Falha.\n");
        }
        return 1;
    }
    if (strcmpi(cmd, "tcptest") == 0) {
        static TcpConn conn;
        uint8_t ip[4];

        terminal_writestring("Resolvendo freeroot.ne-t.org...\n");
        if (!dns_resolve("freeroot.ne-t.org", ip, 3000)) {
            terminal_writestring("DNS falhou.\n"); return 1;
        }

        terminal_writestring("Conectando na porta 80...\n");
        if (!tcp_connect(&conn, ip, 80, 5000)) {
            terminal_writestring("Falha TCP.\n"); return 1;
        }
        terminal_writestring("Conectado! Enviando GET...\n");

        const char *req = "GET / HTTP/1.0\r\nHost: freeroot.ne-t.org\r\n\r\n";
        uint16_t rlen = 0; while (req[rlen]) rlen++;
       tcp_send(&conn, (const uint8_t *)req, rlen);

        uint8_t buf[512];
        int n;
        while ((n = tcp_recv(&conn, buf, 511, 3000)) > 0) {
            buf[n] = 0;
            terminal_writestring((char *)buf);
        }
        tcp_close(&conn);
        terminal_putchar('\n');
        return 1;
    }

    // Outros
    // Script .cha
    char *script = load_script(cmd);
    if (script) {
        const char *args = cmd;                       // o que vem depois do nome vira %1, %2...
        while (*args && *args != ' ') args++;
        run_script(script, args);
        kfree(script);
        return 1;
    }

    terminal_writestring("Comando desconhecido: ");
    terminal_writestring(cmd);
    terminal_putchar('\n');
    return 0;
}

// ----------------------------------------------------------------
// Roda um comando sem escrever nada na tela e devolve o texto que ele imprimiria.
// Usado pelo explorador do Balloon (extrair .zip/.tgz, listar conteudo...).
// tail = 0: guarda o comeco da saida; tail = 1: se estourar, guarda o FINAL (onde ficam os resumos).
// Devolve 0 se rodou, -1 se ja tinha uma captura em andamento.
// ----------------------------------------------------------------
static char *cap_buf;
static int   cap_n, cap_len, cap_tail;

static void cap_hook(char c) {
    if (cap_len < cap_n - 1) { cap_buf[cap_len++] = c; return; }
    if (!cap_tail) return;                                  // cheio: ignora o resto
    int keep = cap_n / 2;                                   // desliza: joga fora a metade mais velha
    for (int i = 0; i < keep; i++) cap_buf[i] = cap_buf[cap_len - keep + i];
    cap_len = keep;
    cap_buf[cap_len++] = c;
}

int shell_capture(const char *cmd, char *buf, int n, int tail) {
    if (!buf || n < 2) return -1;
    buf[0] = 0;
    if (terminal_capturing()) return -1;
    char line[256];
    int i = 0;
    while (cmd[i] && i < (int)sizeof line - 1) { line[i] = cmd[i]; i++; }
    line[i] = 0;
    cap_buf = buf; cap_n = n; cap_len = 0; cap_tail = tail;
    terminal_set_capture(cap_hook);
    execute_command(line);
    terminal_set_capture(0);
    buf[cap_len] = 0;
    return 0;
}

// ----------------------------------------------------------------
// Parsing de múltiplos comandos separados por ';' (com expansão de variáveis)
// ----------------------------------------------------------------
void parse_and_execute(char *line) {
    // Separa nos ';' primeiro e so entao expande as variaveis de cada comando:
    // assim "set A=1; echo $A" funciona e um valor com ';' dentro nao quebra a linha.
    char copy[512];
    int ci = 0;
    while (line[ci] && ci < 511) { copy[ci] = line[ci]; ci++; }
    copy[ci] = '\0';
    char *start = copy;
    char *p = copy;
    while (1) {
        if (*p == ';' || *p == '\0') {
            char saved = *p;
            if (saved == ';') *p = '\0';
            char *cmd = start;
            while (*cmd == ' ') cmd++;
            char *end = cmd;
            while (*end) end++;
            end--;
            while (end > cmd && (*end == ' ' || *end == '\t')) *end-- = '\0';
            if (*cmd != '\0') {
                char expanded[512];
                expand_variables(cmd, expanded, sizeof(expanded));
                if (expanded[0] && !pipeline_run(expanded, execute_command)) execute_command(expanded);
            }
            if (saved == '\0') break;
            *p = ';';
            start = p + 1;
            p = start;
        } else {
            p++;
        }
    }
}

// ----------------------------------------------------------------
// Salva/restaura estado do shell nos terminais
// ----------------------------------------------------------------
// Os comandos tty/exit pedem a troca por aqui; ela acontece quando o comando termina
void shell_request_tty_switch(int n) { tty_switch_pending = n; }

// Roda um script .cha de perfil (se existir). Copia o texto antes: os comandos do script mexem no disco.
static void run_profile(const char *path) {
    const uint8_t *data; uint32_t size; void *rel;
    if (vfs_load(path, &data, &size, &rel) < 0) return;
    char *copy = (char *)kmalloc(size + 1);
    if (copy) { for (uint32_t i = 0; i < size; i++) copy[i] = (char)data[i]; copy[size] = 0; }
    vfs_release(rel);
    if (!copy) return;
    run_script(copy, "");
    kfree(copy);
}

// Primeira vez que o terminal atual entra em uso: variaveis locais salvas, perfis e o comando "run"
static void tty_startup(void) {
    int n = tty_current();
    if (!tty_first_start(n)) return;
    env_load(n);
    run_profile("C:/.VAR/PROFILE.CHA");                       // vale pra todos os terminais
    char p[24] = "C:/.VAR/TTY0.CHA";                          // e o do proprio terminal (n em hexa)
    p[11] = "0123456789ABCDEF"[n & 15];
    run_profile(p);
    const char *rc = tty_active()->run_cmd;
    if (rc[0]) parse_and_execute((char *)rc);
}

static void tty_save_shell_state(void) {
    tty_t *t = tty_active();
    t->drive     = vfs_active();
    t->show_time = show_time;
    t->show_drive= show_drive;
    tty_save_cwds(t);                                  // pasta de C: e de H: neste terminal
    t->hist_count= hist_count;
    t->hist_head = hist_head;
    for (int i = 0; i < HIST_MAX; i++)
        for (int j = 0; j < HIST_LEN; j++)
            t->hist[i][j] = hist[i][j];
}

static void tty_restore_shell_state(void) {
    tty_t *t = tty_active();
    if (vfs_set_active(t->drive) < 0) vfs_set_active('C');   // disquete sumiu? volta pro disco do sistema
    show_time    = t->show_time;
    show_drive   = t->show_drive;
    tty_restore_cwds(t);
    hist_count   = t->hist_count;
    hist_head    = t->hist_head;
    for (int i = 0; i < HIST_MAX; i++)
        for (int j = 0; j < HIST_LEN; j++)
            hist[i][j] = t->hist[i][j];
}

static int do_tty_switch(int n) {
    if (n == tty_current()) return 0;
    tty_save_shell_state();
    tty_save();
    if (tty_switch(n) != 0) {
        tty_restore(tty_current());
        terminal_writestring("Terminal nao disponivel.\n");
        return -1;
    }
    tty_restore_shell_state();
    return 0;
}

// ----------------------------------------------------------------
// Shell principal
// ----------------------------------------------------------------

// ----------------------------------------------------------------
// Interface pro terminal grafico do Balloon
// ----------------------------------------------------------------

// Monta o mesmo prompt do modo texto: "[hh:mm:ss] A:/pasta> " (sem o \n da frente)
void shell_build_prompt(char *buf, int max) {
    int n = 0;
    #define PUT(ch) do { if (n < max - 1) buf[n++] = (ch); } while (0)
    if (show_time) {
        uint8_t h = bcd_to_bin(rtc_read(0x04));
        uint8_t m = bcd_to_bin(rtc_read(0x02));
        uint8_t sec = bcd_to_bin(rtc_read(0x00));
        PUT('['); PUT('0' + h / 10); PUT('0' + h % 10); PUT(':');
        PUT('0' + m / 10); PUT('0' + m % 10); PUT(':');
        PUT('0' + sec / 10); PUT('0' + sec % 10); PUT(']'); PUT(' ');
    }
    if (show_drive) { PUT(vfs_active()); PUT(':'); }
    char pathbuf[64];
    vfs_getcwd(0, pathbuf, sizeof(pathbuf));
    const char *p = pathbuf[0] ? pathbuf : "/";
    while (*p) { PUT(*p); p++; }
    PUT('>'); PUT(' ');
    buf[n] = 0;
    #undef PUT
}

// Completa com TAB sem escrever nada na tela. Se so um candidato serve, ele ja e
// inserido em buf (e len/cur atualizados). Se tem varios, devolve a lista em 'list'
// (nomes separados por espaco) pra quem chamou mostrar. Retorna quantos candidatos.
int shell_complete(char *buf, int *lenp, int *curp, int maxlen, char *list, int listmax) {
    int ws = *curp;
    while (ws > 0 && buf[ws - 1] != ' ') ws--;
    int plen = *curp - ws;
    if (plen >= 31) return 0;
    char prefix[32]; int pi = 0;
    for (int i = ws; i < *curp; i++) prefix[pi++] = buf[i];
    prefix[pi] = 0;
    int is_cmd = (ws == 0);

    char matches[16][16];
    int skip = 0;
    int nm = tc_collect(prefix, plen, is_cmd, matches, &skip);
    if (nm == 0) return 0;

    if (nm == 1) {
        const char *rest = matches[0] + (plen - skip);
        int rlen = 0; while (rest[rlen]) rlen++;
        int add = rlen + (is_cmd ? 1 : 0);
        if (*lenp + add >= maxlen) return 1;
        for (int i = *lenp; i >= *curp; i--) buf[i + add] = buf[i];
        for (int i = 0; i < rlen; i++) buf[*curp + i] = rest[i];
        if (is_cmd) buf[*curp + rlen] = ' ';
        *lenp += add; *curp += add; buf[*lenp] = 0;
        return 1;
    }
    int o = 0;
    for (int i = 0; i < nm; i++) {
        for (int j = 0; matches[i][j] && o < listmax - 2; j++) list[o++] = matches[i][j];
        if (o < listmax - 1) list[o++] = ' ';
    }
    list[o] = 0;
    return nm;
}

void shell_run(void) {
    char buffer[256];

    // Primeira entrada no terminal: variaveis locais, perfis e run_cmd
    tty_startup();

    while (1) {
        if (tty_switch_pending >= 0) {
            int n = tty_switch_pending;
            tty_switch_pending = -1;
            if (do_tty_switch(n) == 0) tty_startup();
            continue;
        }

        terminal_putchar('\n');
        if (show_time) {
            uint8_t h = bcd_to_bin(rtc_read(0x04));
            uint8_t m = bcd_to_bin(rtc_read(0x02));
            uint8_t s = bcd_to_bin(rtc_read(0x00));
            terminal_putchar('[');
            print_dec2(h); terminal_putchar(':');
            print_dec2(m); terminal_putchar(':');
            print_dec2(s); terminal_writestring("] ");
        }
	if (show_drive) {
	    terminal_putchar(vfs_active());
	    terminal_putchar(':');
	}
	char pathbuf[64];
	vfs_getcwd(0, pathbuf, sizeof(pathbuf));
	terminal_writestring(pathbuf[0] ? pathbuf : "/");
	terminal_writestring("> ");

        readline(buffer, sizeof(buffer));
        hist_push(buffer);
        parse_and_execute(buffer);
    }
}
