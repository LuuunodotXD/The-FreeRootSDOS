// browser.c — Navegador de texto HTML do Balloon
//
//  * Parser HTML em fluxo: a página aparece enquanto baixa e o HTML não
//    precisa caber na memória (antes: buffer fixo de 32 KB).
//  * URLs completas: http(s)://host[:porta]/caminho?consulta, links relativos
//    (/x, x.html, ../x, ?q, //host/x) e redirects 301/302/303/307/308.
//  * https e http: sem esquema digitado ("exemplo.org") tenta https primeiro e cai pra http;
//    o download usa o modulo http.c (TLS 1.2, redirects e chunked ja resolvidos la).
//  * Barra de URL editável (cursor, Home/End, Del, clique), botões < > Ir.
//  * ESC cancela o carregamento; o status aparece na barra.
//  * Formatação: títulos, negrito, links, <pre>/<code>, listas (ul/ol),
//    citações, tabelas simples, <hr>, <img alt>, entidades e UTF-8
//    (a fonte da tela é ASCII: acentos viram a letra sem acento).
//
// Módulo de conteúdo (padrão minesweeper.c): não toca em janela/cursor;
// o balloon.c decide como repintar pelos retornos BR_REDRAW_* e pelo hook.

#include "browser.h"
#include "vga12h.h"
#include "ui.h"
#include "keyboard.h"
#include "http.h"
#include "idt.h"
#include <stdint.h>

// ----------------------------------------------------------------
// Cores (índices VGA)
// ----------------------------------------------------------------
#define C_BLACK  0
#define C_BLUE   1
#define C_BROWN  6
#define C_LGRAY  7
#define C_DGRAY  8
#define C_LBLUE  9
#define C_WHITE 15

// ----------------------------------------------------------------
// Limites
// ----------------------------------------------------------------
#define BR_MAX_LINES   400
#define BR_LINE_LEN     68
#define BR_LH           16
#define BR_MAX_RUNS      6
#define BR_MAX_LINKS    64
#define BR_LINK_LEN    120
#define BR_URL_MAX     200
#define BR_HIST_MAX     16
#define BR_TITLE_LEN    32
#define BR_MAX_BODY    (512u * 1024u)
#define BR_IDLE_MS    12000

// atributos de trecho de texto
#define A_BOLD 1
#define A_LINK 2
#define A_CODE 4

// estilo da linha
#define LS_NORMAL  0
#define LS_HEADING 1
#define LS_HR      2

// ----------------------------------------------------------------
// Helpers de string (sem libc)
// ----------------------------------------------------------------
static int  br_sl(const char *s) { int n = 0; while (s[n]) n++; return n; }
static char br_lw(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int  br_isdig(char c) { return c >= '0' && c <= '9'; }
static int  br_isal(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int  br_seq(const char *a, const char *b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == 0 && *b == 0;
}
static int  br_sw(const char *s, const char *p) {      // começa com (case-insens.)
    while (*p) { if (br_lw(*s) != br_lw(*p)) return 0; s++; p++; }
    return 1;
}
static int  br_eqn(const char *a, const char *b, int n) {   // n chars, case-insens.
    for (int i = 0; i < n; i++) if (br_lw(a[i]) != br_lw(b[i])) return 0;
    return 1;
}
static int  br_has(const char *hay, const char *needle) {
    int nl = br_sl(needle);
    for (int i = 0; hay[i]; i++) if (br_eqn(hay + i, needle, nl) && br_sw(hay + i, needle)) return 1;
    return 0;
}
static void br_cp(char *d, const char *s, int max) {
    int i = 0;
    while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}
static int br_ap(char *buf, int pos, int max, const char *s) {
    while (*s && pos < max - 1) buf[pos++] = *s++;
    buf[pos] = 0;
    return pos;
}
static int br_fmt_u(char *out, uint32_t v) {
    char t[12]; int n = 0, p = 0;
    if (v == 0) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) out[p++] = t[--n];
    out[p] = 0;
    return p;
}

// ----------------------------------------------------------------
// URLs
// ----------------------------------------------------------------
typedef struct {
    int      https;              // 1 = https, 0 = http
    char     host[64];
    uint16_t port;
    char     path[BR_URL_MAX];   // inclui ?consulta; sem #fragmento
} BrUrl;

// 1 = ok (http ou https; veja u->https), 0 = inválida, -2 = outro esquema
static int br_url_parse(const char *s, BrUrl *u) {
    const char *p = s;
    int https = 0;
    while (*p == ' ') p++;
    if (br_sw(p, "http://"))       p += 7;
    else if (br_sw(p, "https://")) { https = 1; p += 8; }
    else {
        for (const char *q = p; *q && *q != '/' && *q != '?' && *q != '#'; q++)
            if (q[0] == ':' && q[1] == '/' && q[2] == '/') return -2;
    }
    u->https = https;
    u->port = https ? 443 : 80;
    u->host[0] = 0;
    u->path[0] = '/'; u->path[1] = 0;

    const char *a = p;
    while (*p && *p != '/' && *p != '?' && *p != '#') p++;
    const char *ae = p;
    for (const char *q = a; q < ae; q++) if (*q == '@') a = q + 1;     // user@
    const char *colon = 0;
    for (const char *q = a; q < ae; q++) if (*q == ':') colon = q;
    const char *he = colon ? colon : ae;
    int hl = (int)(he - a);
    if (hl <= 0 || hl >= 64) return 0;
    for (int i = 0; i < hl; i++) u->host[i] = br_lw(a[i]);
    u->host[hl] = 0;
    if (colon) {
        uint32_t pt = 0; int nd = 0;
        for (const char *q = colon + 1; q < ae; q++) {
            if (!br_isdig(*q)) return 0;
            pt = pt * 10 + (uint32_t)(*q - '0');
            if (++nd > 5 || pt > 65535) return 0;
        }
        if (nd == 0 || pt == 0) return 0;
        u->port = (uint16_t)pt;
    }
    if (*p == '/' || *p == '?') {
        int o = 0;
        if (*p == '?') u->path[o++] = '/';
        while (*p && *p != '#' && o < BR_URL_MAX - 1) u->path[o++] = *p++;
        if (*p && *p != '#') return 0;            // caminho longo demais
        u->path[o] = 0;
    }
    return 1;
}

static void br_url_build(const BrUrl *u, char *out) {
    int p = 0;
    p = br_ap(out, p, BR_URL_MAX + 1, u->https ? "https://" : "http://");
    p = br_ap(out, p, BR_URL_MAX + 1, u->host);
    if (u->port != (u->https ? 443 : 80)) {
        char n[8]; br_fmt_u(n, u->port);
        p = br_ap(out, p, BR_URL_MAX + 1, ":");
        p = br_ap(out, p, BR_URL_MAX + 1, n);
    }
    br_ap(out, p, BR_URL_MAX + 1, u->path);
}

// Normaliza "/a/./b/../c" (parte antes do '?').
static void br_norm_path(char *p) {
    char tmp[BR_URL_MAX + 4];
    int o = 0, i = 0, dir = 0;
    while (p[i]) {
        int j = i + 1;
        while (p[j] && p[j] != '/') j++;
        int sl = j - (i + 1);
        dir = 0;
        if (sl == 0)                                     { dir = 1; }
        else if (sl == 1 && p[i + 1] == '.')             { dir = 1; }
        else if (sl == 2 && p[i + 1] == '.' && p[i + 2] == '.') {
            while (o > 0 && tmp[o - 1] != '/') o--;
            if (o > 0) o--;
            dir = 1;
        } else if (o + 1 + sl < BR_URL_MAX - 1) {
            tmp[o++] = '/';
            for (int k = 0; k < sl; k++) tmp[o++] = p[i + 1 + k];
        }
        i = j;
    }
    if (o == 0) tmp[o++] = '/';
    else if (dir && tmp[o - 1] != '/') tmp[o++] = '/';
    tmp[o] = 0;
    br_cp(p, tmp, BR_URL_MAX);
}

// Resolve href contra base. Retorna 0 se não for navegável (mailto:, #x...).
static int br_resolve(const char *base, const char *href, char *out) {
    while (*href == ' ') href++;
    if (!*href || *href == '#') return 0;
    if (br_sw(href, "javascript:") || br_sw(href, "mailto:") ||
        br_sw(href, "tel:") || br_sw(href, "data:")) return 0;

    // esquema explícito?
    for (const char *q = href; *q && *q != '/' && *q != '?' && *q != '#'; q++) {
        if (q[0] == ':' && q[1] == '/' && q[2] == '/') {
            int o = 0;
            for (; href[o] && href[o] != '#' && o < BR_URL_MAX; o++) out[o] = href[o];
            out[o] = 0;
            return 1;
        }
    }
    if (href[0] == '/' && href[1] == '/') {            // //host/x
        BrUrl b0;
        int o = br_ap(out, 0, BR_URL_MAX + 1, (br_url_parse(base, &b0) > 0 && b0.https) ? "https:" : "http:");
        for (int i = 0; href[i] && href[i] != '#' && o < BR_URL_MAX; i++) out[o++] = href[i];
        out[o] = 0;
        return 1;
    }

    BrUrl b;
    if (br_url_parse(base, &b) <= 0) return 0;

    char path[BR_URL_MAX * 2 + 8];
    int o = 0;
    if (href[0] == '/') {
        // caminho absoluto
    } else if (href[0] == '?') {
        for (int i = 0; b.path[i] && b.path[i] != '?'; i++) path[o++] = b.path[i];
    } else {
        int last = 0;
        for (int i = 0; b.path[i] && b.path[i] != '?'; i++) if (b.path[i] == '/') last = i;
        for (int i = 0; i <= last; i++) path[o++] = b.path[i];
    }
    for (int i = 0; href[i] && href[i] != '#' && o < (int)sizeof(path) - 1; i++) path[o++] = href[i];
    path[o] = 0;

    int q = 0;                                          // separa a consulta
    while (path[q] && path[q] != '?') q++;
    char query[BR_URL_MAX]; int ql = 0;
    if (path[q] == '?') { for (int i = q; path[i] && ql < BR_URL_MAX - 1; i++) query[ql++] = path[i]; path[q] = 0; }
    query[ql] = 0;
    br_norm_path(path);
    if (br_sl(path) + ql >= BR_URL_MAX) return 0;

    BrUrl n;
    br_cp(n.host, b.host, 64);
    n.port = b.port;
    n.https = b.https;
    int p = br_ap(n.path, 0, BR_URL_MAX, path);
    br_ap(n.path, p, BR_URL_MAX, query);
    br_url_build(&n, out);
    return 1;
}

// Texto digitado -> URL completa. 0 se vazio.
static int br_normalize(const char *in, char *out) {
    while (*in == ' ') in++;
    int l = br_sl(in);
    while (l > 0 && in[l - 1] == ' ') l--;
    if (l <= 0) return 0;
    int o = 0;
    // sem esquema: deixa assim, o http_fetch tenta https primeiro e cai pra http
    for (int i = 0; i < l && o < BR_URL_MAX; i++) out[o++] = in[i];
    out[o] = 0;
    return 1;
}

// ----------------------------------------------------------------
// Estado da página
// ----------------------------------------------------------------
typedef struct { uint8_t start, end, attr, link; } BrRun;

static char    br_lines[BR_MAX_LINES][BR_LINE_LEN + 1];
static uint8_t br_line_style[BR_MAX_LINES];
static uint8_t br_line_nruns[BR_MAX_LINES];
static BrRun   br_line_runs[BR_MAX_LINES][BR_MAX_RUNS];
static int     br_nlines = 0;
static int     br_scroll = 0;
static int     br_truncated = 0;
static int     br_last_vis = 1000;

static char    br_links[BR_MAX_LINKS][BR_LINK_LEN];
static int     br_nlinks = 0;

static char    br_title[BR_TITLE_LEN];
static int     br_has_title = 0;

// ---- barra de URL ----
static char    br_url[BR_URL_MAX + 1];
static int     br_url_len = 0, br_url_cur = 0, br_url_view = 0, br_url_sel = 0;
static char    br_cur_url[BR_URL_MAX + 1];        // URL da página exibida (base p/ links)

// ---- histórico ----
static char    br_hist[BR_HIST_MAX][BR_URL_MAX + 1];
static int     br_hist_len = 0, br_hist_pos = -1;

// ---- carregamento ----
static int     br_loading = 0;
static char    br_status[72];
static browser_redraw_fn br_hook = 0;

void browser_set_redraw_hook(browser_redraw_fn fn) { br_hook = fn; }

static void br_url_set(const char *s) {
    br_cp(br_url, s, BR_URL_MAX + 1);
    br_url_len = br_sl(br_url);
    br_url_cur = br_url_len;
    br_url_view = 0;
    br_url_sel = 1;                    // "tudo selecionado": digitar substitui
}

// ----------------------------------------------------------------
// Construtor de linhas
// ----------------------------------------------------------------
static char    cur_ch[BR_LINE_LEN + 1];
static uint8_t cur_at[BR_LINE_LEN + 1];
static int8_t  cur_lk[BR_LINE_LEN + 1];
static int     cpos = 0;            // caracteres na linha atual
static int     sws = 1;             // início de linha / último foi espaço
static int     line_begun = 0;
static int     line_ind = 0;        // colunas de indentação/prefixo (não quebram)

// estado do parser
enum { P_TEXT, P_LT, P_TAG, P_COMMENT, P_ENTITY, P_SKIP, P_SKIPCLOSE };
static int     p_state = P_TEXT;
static char    tagbuf[300];
static int     taglen = 0;
static char    entbuf[12];
static int     entlen = 0;
static int     skip_kind = 0, skip_match = 0;
static int     comment_dashes = 0;
static int     utf_need = 0;
static uint32_t utf_cp = 0;
static int     p_plain = 0;
static int     in_pre = 0, pre_first = 0, in_title = 0, in_heading = 0;
static int     bold_depth = 0, code_depth = 0, cur_link_id = -1;
static int     list_depth = 0, bq_depth = 0;
static uint8_t list_ol[4];
static int     list_cnt[4];
static char    pending_prefix[8];

static void br_invalidate_shadow(void);

static void br_commit(int len, uint8_t style, int force) {
    if (br_nlines >= BR_MAX_LINES - 1 && !force) { br_truncated = 1; return; }
    if (br_nlines >= BR_MAX_LINES) return;
    int i;
    for (i = 0; i < len && i < BR_LINE_LEN; i++) br_lines[br_nlines][i] = cur_ch[i];
    br_lines[br_nlines][i] = 0;
    len = i;
    br_line_style[br_nlines] = style;
    int nr = 0;
    i = 0;
    while (i < len && nr < BR_MAX_RUNS) {
        uint8_t a = cur_at[i];
        int8_t  lk = cur_lk[i];
        if (!a) { i++; continue; }
        int j = i + 1;
        while (j < len && cur_at[j] == a && cur_lk[j] == lk) j++;
        br_line_runs[br_nlines][nr].start = (uint8_t)i;
        br_line_runs[br_nlines][nr].end   = (uint8_t)j;
        br_line_runs[br_nlines][nr].attr  = a;
        br_line_runs[br_nlines][nr].link  = (uint8_t)(lk < 0 ? 0 : lk);
        nr++;
        i = j;
    }
    br_line_nruns[br_nlines] = (uint8_t)nr;
    br_nlines++;
}

static void br_flush(void) {
    br_commit(cpos, in_heading ? LS_HEADING : LS_NORMAL, 0);
    cpos = 0; sws = 1; line_begun = 0; line_ind = 0;
}
static void br_break(void) { if (cpos > 0) br_flush(); }
static void br_blank(void) {
    if (br_nlines > 0 && (br_lines[br_nlines - 1][0] || br_line_style[br_nlines - 1] == LS_HR))
        br_commit(0, LS_NORMAL, 0);
}
static void br_para(void) { br_break(); br_blank(); }

static void br_put(char c, uint8_t at, int8_t lk) {
    if (cpos >= BR_LINE_LEN) return;
    cur_ch[cpos] = c; cur_at[cpos] = at; cur_lk[cpos] = lk; cpos++;
}

static int br_indent(void) {
    int ind = bq_depth * 3 + list_depth * 2;
    return ind > 20 ? 20 : ind;
}

static void br_begin_line(void) {
    if (line_begun) return;
    line_begun = 1;
    int ind = br_indent();
    int plen = br_sl(pending_prefix);
    int first = plen ? ind - plen : ind;
    if (first < 0) first = 0;
    for (int i = 0; i < first; i++) br_put(' ', 0, -1);
    for (int i = 0; i < plen; i++) br_put(pending_prefix[i], 0, -1);
    pending_prefix[0] = 0;
    line_ind = cpos;
    sws = 1;
}

// Quebra de linha por palavra (fora de <pre>).
static void br_wrap(void) {
    static char    rch[BR_LINE_LEN + 1];
    static uint8_t rat[BR_LINE_LEN + 1];
    static int8_t  rlk[BR_LINE_LEN + 1];
    int w = -1;
    for (int k = cpos - 1; k > line_ind; k--) if (cur_ch[k] == ' ') { w = k; break; }
    int rn = 0;
    if (w > 0) {
        for (int k = w + 1; k < cpos; k++) { rch[rn] = cur_ch[k]; rat[rn] = cur_at[k]; rlk[rn] = cur_lk[k]; rn++; }
        br_commit(w, in_heading ? LS_HEADING : LS_NORMAL, 0);
    } else {
        br_commit(cpos, in_heading ? LS_HEADING : LS_NORMAL, 0);
    }
    cpos = 0; line_begun = 1;
    int ind = br_indent();
    for (int i = 0; i < ind; i++) br_put(' ', 0, -1);
    line_ind = cpos;
    for (int i = 0; i < rn; i++) br_put(rch[i], rat[i], rlk[i]);
    sws = (cpos > 0 && cur_ch[cpos - 1] == ' ');
}

// Entrada de um caractere ASCII já decodificado.
static void br_text_char(char c) {
    if ((unsigned char)c < 32 && c != '\n' && c != '\r' && c != '\t') return;
    if (c == 127) return;

    if (in_title) {
        int l = br_sl(br_title);
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (l > 0 && br_title[l - 1] != ' ' && l < BR_TITLE_LEN - 1) { br_title[l] = ' '; br_title[l + 1] = 0; }
        } else if (l < BR_TITLE_LEN - 1) { br_title[l] = c; br_title[l + 1] = 0; br_has_title = 1; }
        return;
    }
    if (br_truncated) return;

    uint8_t at = (uint8_t)((bold_depth ? A_BOLD : 0) | ((code_depth || (in_pre && !p_plain)) ? A_CODE : 0) |
                           (cur_link_id >= 0 ? A_LINK : 0));
    int8_t lk = (int8_t)cur_link_id;

    if (in_pre) {
        if (c == '\r') return;
        if (c == '\n') {
            if (pre_first) { pre_first = 0; return; }
            br_flush();
            return;
        }
        pre_first = 0;
        int reps = 1; char ch = c;
        if (c == '\t') { reps = 4; ch = ' '; }
        for (int r = 0; r < reps; r++) {
            if (!line_begun) { line_begun = 1; line_ind = 0; }
            if (cpos >= BR_LINE_LEN) { br_flush(); line_begun = 1; }
            br_put(ch, at, lk);
        }
        return;
    }
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        if (!sws && cpos > 0) { br_put(' ', at, lk); sws = 1; }
        return;
    }
    br_begin_line();
    if (cpos >= BR_LINE_LEN) br_wrap();
    br_put(c, at, lk);
    sws = 0;
}

static void br_text_str(const char *s) { while (*s) br_text_char(*s++); }

// ----------------------------------------------------------------
// UTF-8 / Latin-1 / entidades  ->  ASCII
// ----------------------------------------------------------------
static int br_cp_to_ascii(uint32_t cp, char *s) {
    static const char hi[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTs";   // U+00C0..DF
    static const char lo[] = "aaaaaaaceeeeiiiidnooooo/ouuuuyty";   // U+00E0..FF
    const char *r = 0;
    if (cp < 128)               { s[0] = (char)cp; return 1; }
    if (cp >= 0xC0 && cp <= 0xDF) { s[0] = hi[cp - 0xC0]; return 1; }
    if (cp >= 0xE0 && cp <= 0xFF) { s[0] = lo[cp - 0xE0]; return 1; }
    switch (cp) {
        case 0xA0: r = " "; break;       case 0xA1: r = "!"; break;
        case 0xA9: r = "(c)"; break;     case 0xAB: r = "<<"; break;
        case 0xAD: r = "-"; break;       case 0xAE: r = "(R)"; break;
        case 0xB0: r = "o"; break;       case 0xB1: r = "+-"; break;
        case 0xB2: r = "2"; break;       case 0xB3: r = "3"; break;
        case 0xB5: r = "u"; break;       case 0xB7: r = "."; break;
        case 0xBB: r = ">>"; break;      case 0xBC: r = "1/4"; break;
        case 0xBD: r = "1/2"; break;     case 0xBE: r = "3/4"; break;
        case 0xBF: r = "?"; break;
        case 0x152: r = "OE"; break;     case 0x153: r = "oe"; break;
        case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014:
        case 0x2015: case 0x2212: r = "-"; break;
        case 0x2018: case 0x2019: case 0x201B: case 0x2032: r = "'"; break;
        case 0x201A: r = ","; break;
        case 0x201C: case 0x201D: case 0x201E: case 0x2033: r = "\""; break;
        case 0x2022: case 0x25CF: case 0x25AA: r = "*"; break;
        case 0x2026: r = "..."; break;   case 0x20AC: r = "EUR"; break;
        case 0x2122: r = "(TM)"; break;  case 0x2190: r = "<-"; break;
        case 0x2192: r = "->"; break;    case 0x2191: r = "^"; break;
        case 0x2193: r = "v"; break;     case 0x2264: r = "<="; break;
        case 0x2265: r = ">="; break;
        default: r = "?"; break;
    }
    int n = 0;
    while (r[n]) { s[n] = r[n]; n++; }
    return n;
}

static void br_emit_cp(uint32_t cp) {
    char s[6];
    int n = br_cp_to_ascii(cp, s);
    for (int i = 0; i < n; i++) br_text_char(s[i]);
}

static void br_text_byte(uint8_t b) {
    if (utf_need > 0) {
        if ((b & 0xC0) == 0x80) {
            utf_cp = (utf_cp << 6) | (b & 0x3F);
            if (--utf_need == 0) br_emit_cp(utf_cp);
            return;
        }
        utf_need = 0;                      // sequência inválida: segue normal
    }
    if (b < 0x80) { br_text_char((char)b); return; }
    if (b >= 0xC2 && b <= 0xDF)      { utf_need = 1; utf_cp = b & 0x1F; }
    else if (b >= 0xE0 && b <= 0xEF) { utf_need = 2; utf_cp = b & 0x0F; }
    else if (b >= 0xF0 && b <= 0xF4) { utf_need = 3; utf_cp = b & 0x07; }
    else br_emit_cp(b);                    // Latin-1 isolado
}

static void br_entity(const char *e, int n) {
    static const struct { const char *n; const char *r; } tab[] = {
        {"amp","&"},{"lt","<"},{"gt",">"},{"quot","\""},{"apos","'"},{"nbsp"," "},
        {"copy","(c)"},{"reg","(R)"},{"trade","(TM)"},{"mdash","-"},{"ndash","-"},
        {"hellip","..."},{"laquo","<<"},{"raquo",">>"},{"bull","*"},{"middot","."},
        {"times","x"},{"euro","EUR"},{"lsquo","'"},{"rsquo","'"},{"ldquo","\""},
        {"rdquo","\""},{"deg","o"},{"plusmn","+-"},{"frac12","1/2"},{"larr","<-"},
        {"rarr","->"},{"szlig","ss"},{"aelig","ae"},{"AElig","AE"},{"oelig","oe"},
        {"iexcl","!"},{"iquest","?"},{"sect","S"},{"para","P"},{"pound","GBP"},
        {"yen","JPY"},{"cent","c"},{"shy","-"},{"ensp"," "},{"emsp"," "},{"thinsp"," "},
    };
    char nm[12];
    if (n <= 0 || n > 10) { br_text_char('&'); for (int i = 0; i < n; i++) br_text_char(e[i]); br_text_char(';'); return; }
    for (int i = 0; i < n; i++) nm[i] = e[i];
    nm[n] = 0;
    if (nm[0] == '#') {
        uint32_t cp = 0;
        if (nm[1] == 'x' || nm[1] == 'X') {
            for (int i = 2; i < n; i++) {
                char c = nm[i]; int d;
                if (c >= '0' && c <= '9') d = c - '0';
                else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
                else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
                else { d = -1; }
                if (d < 0) { br_text_char('?'); return; }
                cp = cp * 16 + (uint32_t)d;
            }
        } else {
            for (int i = 1; i < n; i++) { if (!br_isdig(nm[i])) { br_text_char('?'); return; } cp = cp * 10 + (uint32_t)(nm[i] - '0'); }
        }
        br_emit_cp(cp);
        return;
    }
    for (unsigned i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
        if (br_seq(nm, tab[i].n)) { br_text_str(tab[i].r); return; }
    // acentuadas: eacute, agrave, ccedil, ntilde, uuml, aring, oslash...
    static const char *suf[] = { "acute", "grave", "circ", "tilde", "uml", "cedil", "ring", "slash" };
    for (unsigned i = 0; i < sizeof(suf) / sizeof(suf[0]); i++) {
        int sl = br_sl(suf[i]);
        if (n > sl && br_seq(nm + n - sl, suf[i])) { br_text_char(nm[0]); return; }
    }
    br_text_char('&'); br_text_str(nm); br_text_char(';');     // desconhecida: literal
}

// ----------------------------------------------------------------
// Tags HTML
// ----------------------------------------------------------------
static int br_attr(const char *t, int n, const char *want, char *out, int max) {
    int i = 0;
    while (i < n) {
        while (i < n && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r' || t[i] == '/')) i++;
        int ns = i;
        while (i < n && t[i] != '=' && t[i] != ' ' && t[i] != '\t' && t[i] != '\n' && t[i] != '\r' && t[i] != '/') i++;
        int nl = i - ns;
        while (i < n && (t[i] == ' ' || t[i] == '\t')) i++;
        int has = 0, vs = 0, ve = 0;
        if (i < n && t[i] == '=') {
            i++;
            while (i < n && (t[i] == ' ' || t[i] == '\t')) i++;
            if (i < n && (t[i] == '"' || t[i] == '\'')) {
                char q = t[i++]; vs = i;
                while (i < n && t[i] != q) i++;
                ve = i; if (i < n) i++;
            } else {
                vs = i;
                while (i < n && t[i] != ' ' && t[i] != '\t' && t[i] != '\n' && t[i] != '\r') i++;
                ve = i;
            }
            has = 1;
        }
        if (nl > 0 && has) {
            int k = 0, ok = 1;
            while (want[k]) { if (k >= nl || br_lw(t[ns + k]) != want[k]) { ok = 0; break; } k++; }
            if (ok && k == nl) {
                int len = ve - vs; if (len > max - 1) len = max - 1;
                for (int j = 0; j < len; j++) out[j] = t[vs + j];
                out[len] = 0;
                return 1;
            }
        }
    }
    return 0;
}

static void br_unescape_amp(char *s) {          // "&amp;" -> "&" (URLs com consulta)
    int o = 0;
    for (int i = 0; s[i]; ) {
        if (s[i] == '&' && br_eqn(s + i, "&amp;", 5)) { s[o++] = '&'; i += 5; }
        else s[o++] = s[i++];
    }
    s[o] = 0;
}

static void br_handle_tag(const char *t, int n) {
    int i = 0, closing = 0;
    if (n > 0 && t[0] == '/') { closing = 1; i = 1; }
    char nm[12]; int nl = 0;
    while (i < n && nl < 11 && (br_isal(t[i]) || br_isdig(t[i]))) nm[nl++] = br_lw(t[i++]);
    nm[nl] = 0;
    if (nl == 0) return;                          // <!DOCTYPE>, <?xml ...>
    const char *rest = t + i; int rn = n - i;

    if (!closing && (br_seq(nm, "script") || br_seq(nm, "style"))) {
        p_state = P_SKIP; skip_kind = br_seq(nm, "script") ? 1 : 2; skip_match = 0;
        return;
    }
    if (br_seq(nm, "title")) {
        in_title = !closing;
        if (!closing) { br_title[0] = 0; br_has_title = 0; }
        else { int l = br_sl(br_title); while (l > 0 && br_title[l - 1] == ' ') br_title[--l] = 0; }
        return;
    }

    if (nm[0] == 'h' && nm[1] >= '1' && nm[1] <= '6' && nm[2] == 0) {
        if (!closing) { br_para(); in_heading = 1; }
        else          { br_break(); in_heading = 0; br_para(); }
        return;
    }
    if (br_seq(nm, "p") || br_seq(nm, "table")) { br_para(); return; }
    if (br_seq(nm, "br")) { if (!closing) { if (cpos > 0) br_flush(); else br_commit(0, LS_NORMAL, 0); } return; }
    if (br_seq(nm, "hr")) { if (!closing) { br_break(); br_commit(0, LS_HR, 0); } return; }

    if (br_seq(nm, "ul") || br_seq(nm, "ol")) {
        if (!closing) {
            if (list_depth == 0) br_para(); else br_break();
            if (list_depth < 4) { list_ol[list_depth] = (uint8_t)br_seq(nm, "ol"); list_cnt[list_depth] = 0; list_depth++; }
        } else {
            br_break();
            if (list_depth > 0) list_depth--;
            if (list_depth == 0) br_para();
        }
        return;
    }
    if (br_seq(nm, "li")) {
        br_break();
        if (!closing) {
            pending_prefix[0] = 0;
            if (list_depth > 0 && list_ol[list_depth - 1]) {
                char num[12]; int l = br_fmt_u(num, (uint32_t)++list_cnt[list_depth - 1]);
                if (l > 3) l = 3;
                int p = 0;
                for (int k = 0; k < l; k++) pending_prefix[p++] = num[k];
                pending_prefix[p++] = '.'; pending_prefix[p++] = ' '; pending_prefix[p] = 0;
            } else { pending_prefix[0] = '*'; pending_prefix[1] = ' '; pending_prefix[2] = 0; }
        }
        return;
    }
    if (br_seq(nm, "blockquote")) {
        br_para();
        if (!closing) { if (bq_depth < 6) bq_depth++; } else if (bq_depth > 0) bq_depth--;
        return;
    }
    if (br_seq(nm, "pre")) {
        if (!closing) { br_para(); in_pre = 1; pre_first = 1; }
        else          { br_break(); in_pre = 0; br_para(); }
        return;
    }
    if (br_seq(nm, "code") || br_seq(nm, "tt") || br_seq(nm, "kbd") || br_seq(nm, "samp")) {
        if (!closing) code_depth++; else if (code_depth > 0) code_depth--;
        return;
    }
    if (br_seq(nm, "b") || br_seq(nm, "strong") || br_seq(nm, "th")) {
        if (!closing) bold_depth++; else if (bold_depth > 0) bold_depth--;
        if (br_seq(nm, "th") && !closing && cpos > 0) br_text_str(" | ");
        return;
    }
    if (br_seq(nm, "td")) { if (!closing && cpos > 0) br_text_str(" | "); return; }
    if (br_seq(nm, "a")) {
        if (closing) { cur_link_id = -1; return; }
        char href[BR_LINK_LEN];
        if (br_attr(rest, rn, "href", href, BR_LINK_LEN) && href[0] && href[0] != '#' &&
            !br_sw(href, "javascript:") && !br_sw(href, "mailto:") && !br_sw(href, "tel:") &&
            br_nlinks < BR_MAX_LINKS) {
            br_unescape_amp(href);
            br_cp(br_links[br_nlinks], href, BR_LINK_LEN);
            cur_link_id = br_nlinks++;
        }
        return;
    }
    if (br_seq(nm, "img")) {
        if (closing) return;
        char alt[40];
        if (!br_attr(rest, rn, "alt", alt, sizeof alt) || !alt[0]) br_cp(alt, "img", sizeof alt);
        br_text_char('['); for (int k = 0; alt[k]; k++) br_text_byte((uint8_t)alt[k]); br_text_char(']');
        return;
    }
    if (br_seq(nm, "div") || br_seq(nm, "tr") || br_seq(nm, "section") || br_seq(nm, "article") ||
        br_seq(nm, "header") || br_seq(nm, "footer") || br_seq(nm, "nav") || br_seq(nm, "main") ||
        br_seq(nm, "aside") || br_seq(nm, "form") || br_seq(nm, "address") || br_seq(nm, "center") ||
        br_seq(nm, "figure") || br_seq(nm, "figcaption") || br_seq(nm, "caption") ||
        br_seq(nm, "dt") || br_seq(nm, "dd") || br_seq(nm, "dl") || br_seq(nm, "option")) {
        br_break();
        return;
    }
}

// ----------------------------------------------------------------
// Parser em fluxo
// ----------------------------------------------------------------
static void br_page_begin(int plain) {
    br_nlines = 0; br_scroll = 0; br_nlinks = 0; br_truncated = 0;
    br_title[0] = 0; br_has_title = 0;
    cpos = 0; sws = 1; line_begun = 0; line_ind = 0;
    p_state = P_TEXT; taglen = 0; entlen = 0; skip_kind = 0; skip_match = 0;
    comment_dashes = 0; utf_need = 0; utf_cp = 0;
    p_plain = plain;
    in_pre = plain; pre_first = 0; in_title = 0; in_heading = 0;
    bold_depth = 0; code_depth = 0; cur_link_id = -1;
    list_depth = 0; bq_depth = 0; pending_prefix[0] = 0;
    br_invalidate_shadow();
}

static void br_page_end(void) {
    if (cpos > 0) br_flush();
}

static void br_feed_byte(uint8_t b) {
    char lc;
    switch (p_state) {
    case P_SKIP: {
        const char *pat = (skip_kind == 1) ? "</script" : "</style";
        lc = br_lw((char)b);
        if (lc == pat[skip_match]) { skip_match++; if (!pat[skip_match]) p_state = P_SKIPCLOSE; }
        else skip_match = (lc == '<') ? 1 : 0;
        return;
    }
    case P_SKIPCLOSE:
        if (b == '>') { p_state = P_TEXT; skip_kind = 0; }
        return;
    case P_COMMENT:
        if (b == '-') comment_dashes++;
        else if (b == '>' && comment_dashes >= 2) { p_state = P_TEXT; comment_dashes = 0; }
        else comment_dashes = 0;
        return;
    case P_LT:
        if (br_isal((char)b) || b == '/' || b == '!' || b == '?') {
            p_state = P_TAG; taglen = 0; tagbuf[taglen++] = (char)b;
        } else {
            p_state = P_TEXT; br_text_char('<'); br_feed_byte(b);
        }
        return;
    case P_TAG:
        if (b == '>') {
            tagbuf[taglen] = 0;
            p_state = P_TEXT;
            br_handle_tag(tagbuf, taglen);
        } else {
            if (taglen < (int)sizeof(tagbuf) - 1) tagbuf[taglen++] = (char)b;
            if (taglen == 3 && tagbuf[0] == '!' && tagbuf[1] == '-' && tagbuf[2] == '-') {
                p_state = P_COMMENT; comment_dashes = 0;
            }
        }
        return;
    case P_ENTITY:
        if (b == ';') { br_entity(entbuf, entlen); p_state = P_TEXT; }
        else if ((br_isal((char)b) || br_isdig((char)b) || b == '#') && entlen < 10) entbuf[entlen++] = (char)b;
        else {
            br_text_char('&');
            for (int i = 0; i < entlen; i++) br_text_char(entbuf[i]);
            p_state = P_TEXT;
            br_feed_byte(b);
        }
        return;
    default:
        break;
    }
    // P_TEXT
    if (b == '<') { p_state = P_LT; return; }
    if (b == '&') { p_state = P_ENTITY; entlen = 0; return; }
    br_text_byte(b);
}

static void br_feed(const uint8_t *d, int n) {
    if (p_plain) { for (int i = 0; i < n; i++) br_text_byte(d[i]); return; }
    for (int i = 0; i < n; i++) br_feed_byte(d[i]);
}

// Mensagem de erro como página.
static void br_error(const char *a, const char *b) {
    br_page_begin(0);
    br_text_str(a); br_flush();
    if (b && b[0]) { br_text_str(b); br_flush(); }
    if (br_hook) br_hook(BR_REDRAW_CONTENT);
}

static void br_force_line(const char *s) {
    if (cpos > 0) br_flush();
    cpos = 0;
    for (int i = 0; s[i] && i < BR_LINE_LEN; i++) { cur_ch[cpos] = s[i]; cur_at[cpos] = 0; cur_lk[cpos] = -1; cpos++; }
    br_commit(cpos, LS_NORMAL, 1);
    cpos = 0; sws = 1; line_begun = 0;
}

// ----------------------------------------------------------------
// HTTP
// ----------------------------------------------------------------
#define FR_ERR      0
#define FR_DONE     1
#define FR_PARTIAL  2
#define FR_CANCEL   3


static void br_set_status(const char *a, uint32_t num, const char *b) {
    int p = br_ap(br_status, 0, (int)sizeof br_status, a);
    if (num != (uint32_t)-1) { char t[12]; br_fmt_u(t, num); p = br_ap(br_status, p, (int)sizeof br_status, t); }
    if (b) br_ap(br_status, p, (int)sizeof br_status, b);
    if (br_hook) br_hook(BR_REDRAW_URL);
}

static int br_poll_cancel(void) {
    int c = 0;
    while (keyboard_available()) { int k = getchar_nonblock(); if (k == KEY_ESC) c = 1; }
    return c;
}

static void br_redraw_progress(uint32_t bytes) {
    br_set_status("Baixando ", bytes / 1024, " KB  (ESC cancela)");
    if (br_hook) br_hook(BR_REDRAW_CONTENT);
}

// Estado do carregamento em andamento (o http.c chama o gancho e o callback abaixo)
static HttpResult br_res;
static struct {
    int      started;      // br_page_begin ja foi chamado
    int      reject;       // tipo de conteudo que a gente nao sabe mostrar
    int      cancel;       // o usuario apertou ESC
    uint32_t body;         // bytes do corpo entregues ao parser
    uint32_t last_draw;
    int      last_stage;
} br_ld;

// Chamado pelo http.c entre as etapas e enquanto espera dados. Devolver 1 = parar.
static int br_http_poll(int stage, const char *host, uint32_t bytes) {
    if (br_poll_cancel()) { br_ld.cancel = 1; return 1; }
    if (br_ld.reject || br_truncated || bytes > BR_MAX_BODY) return 1;
    if (stage != br_ld.last_stage) {
        br_ld.last_stage = stage;
        if      (stage == HTTP_ST_DNS)     br_set_status("Resolvendo ", (uint32_t)-1, host);
        else if (stage == HTTP_ST_CONNECT) br_set_status("Conectando a ", (uint32_t)-1, host);
        else if (stage == HTTP_ST_WAIT)    br_set_status("Aguardando resposta de ", (uint32_t)-1, host);
    }
    if (stage == HTTP_ST_BODY) {
        uint32_t now = timer_get_ticks();
        if (now - br_ld.last_draw >= 250) { br_ld.last_draw = now; br_redraw_progress(bytes); }
    }
    return 0;
}

// Cada pedaco do corpo (ja sem chunked). O primeiro decide se e HTML, texto puro ou nao suportado.
static void br_body_cb(const uint8_t *d, uint32_t n, void *ctx) {
    (void)ctx;
    if (br_ld.reject) return;
    if (!br_ld.started) {
        const char *ct = br_res.ctype;
        int plain = 0;
        if (ct[0] && !br_has(ct, "html")) {
            if (br_sw(ct, "text/") || br_has(ct, "xml") || br_has(ct, "json") || br_has(ct, "javascript")) plain = 1;
            else { br_ld.reject = 1; return; }
        }
        br_page_begin(plain);
        br_ld.started = 1;
        if (br_res.status >= 400) {
            char b[24]; int p = br_ap(b, 0, sizeof b, "[HTTP ");
            char num[12]; br_fmt_u(num, (uint32_t)br_res.status);
            p = br_ap(b, p, sizeof b, num); br_ap(b, p, sizeof b, "]");
            br_text_str(b); br_flush();
        }
    }
    br_feed(d, (int)n);
    br_ld.body += n;
}

// Baixa a pagina (https ou http, redirects e chunked ficam por conta do http.c).
// Retorna FR_*; fin = URL final (com esquema), usada como base dos links.
static int br_load(const char *start, char *fin) {
    br_ld.started = 0; br_ld.reject = 0; br_ld.cancel = 0; br_ld.body = 0;
    br_ld.last_draw = timer_get_ticks(); br_ld.last_stage = 0;
    br_loading = 1;
    br_cp(fin, start, BR_URL_MAX + 1);

    http_set_verbose(0);                  // em modo grafico nao pode escrever no terminal de texto
    http_set_poll(br_http_poll);
    int rc = http_fetch(start, br_body_cb, 0, &br_res);
    http_set_poll(0);
    http_set_verbose(1);
    br_loading = 0;
    br_status[0] = 0;

    if (rc < 0) {
        if (br_res.cancelled || br_ld.cancel) return FR_CANCEL;      // a pagina antiga continua na tela
        br_error(br_res.err ? br_res.err : "erro desconhecido", start);
        return FR_ERR;
    }

    // URL final = esquema + host + porta + caminho da resposta
    BrUrl f;
    f.https = br_res.used_https;
    f.port  = br_res.port ? br_res.port : (uint16_t)(f.https ? 443 : 80);
    if (br_sl(br_res.host) < (int)sizeof f.host && br_sl(br_res.path) < BR_URL_MAX) {
        br_cp(f.host, br_res.host, (int)sizeof f.host);
        br_cp(f.path, br_res.path, BR_URL_MAX);
        br_url_build(&f, fin);
    }

    if (br_ld.reject) { br_error("Tipo de conteudo nao suportado:", br_res.ctype); return FR_ERR; }
    if (!br_ld.started) {
        if (br_ld.cancel) return FR_CANCEL;
        br_page_begin(0);                                            // corpo vazio
        if (br_res.status >= 400) {
            char b[24]; int p = br_ap(b, 0, sizeof b, "[HTTP ");
            char num[12]; br_fmt_u(num, (uint32_t)br_res.status);
            p = br_ap(b, p, sizeof b, num); br_ap(b, p, sizeof b, "]");
            br_text_str(b); br_flush();
        } else { br_text_str("Resposta vazia de: "); br_text_str(br_res.host); br_flush(); }
        if (br_hook) br_hook(BR_REDRAW_CONTENT);
        return FR_DONE;
    }

    br_page_end();
    if (br_truncated || br_ld.body > BR_MAX_BODY) { br_force_line("-- pagina truncada (limite do navegador) --"); return FR_DONE; }
    if (br_ld.cancel) { br_force_line("-- carregamento cancelado --"); return FR_PARTIAL; }
    if (br_res.err) {
        br_force_line(br_has(br_res.err, "tempo") ? "-- tempo esgotado: pagina incompleta --"
                                                  : "-- conexao interrompida: pagina incompleta --");
    }
    return FR_DONE;
}

// ----------------------------------------------------------------
// Navegação e histórico
// ----------------------------------------------------------------
static void br_hist_push(const char *url) {
    if (br_hist_pos >= 0 && br_seq(br_hist[br_hist_pos], url)) return;      // recarga
    br_hist_pos++;
    if (br_hist_pos >= BR_HIST_MAX) {
        for (int i = 1; i < BR_HIST_MAX; i++) br_cp(br_hist[i - 1], br_hist[i], BR_URL_MAX + 1);
        br_hist_pos = BR_HIST_MAX - 1;
    }
    br_cp(br_hist[br_hist_pos], url, BR_URL_MAX + 1);
    br_hist_len = br_hist_pos + 1;
}

static void br_navigate_to(const char *url, int push) {
    char req[BR_URL_MAX + 1], fin[BR_URL_MAX + 1];
    br_cp(req, url, sizeof req);
    int r = br_load(req, fin);
    if (r == FR_DONE || r == FR_PARTIAL) {
        br_cp(br_cur_url, fin, sizeof br_cur_url);
        br_url_set(fin);
        if (push) br_hist_push(fin);
    } else if (r == FR_CANCEL) {
        br_url_set(br_cur_url);
    } else {
        br_url_set(req);                 // mostra o que falhou, p/ corrigir
    }
}

static int br_nav_from_bar(void) {
    char norm[BR_URL_MAX + 1];
    if (!br_normalize(br_url, norm)) return BR_REDRAW_NONE;
    br_navigate_to(norm, 1);
    return BR_REDRAW_FULL;
}

static int br_go_hist(int pos) {
    if (pos < 0 || pos >= br_hist_len) return BR_REDRAW_NONE;
    char u[BR_URL_MAX + 1];
    br_cp(u, br_hist[pos], sizeof u);
    br_hist_pos = pos;
    br_navigate_to(u, 0);
    return BR_REDRAW_FULL;
}

// ----------------------------------------------------------------
// Init
// ----------------------------------------------------------------
void browser_init(void) {
    br_page_begin(0);
    br_cur_url[0] = 0;
    br_url[0] = 0; br_url_len = 0; br_url_cur = 0; br_url_view = 0; br_url_sel = 0;
    br_hist_len = 0; br_hist_pos = -1;
    br_loading = 0; br_status[0] = 0;
}

const char *browser_page_title(void) { return br_has_title ? br_title : 0; }

// ----------------------------------------------------------------
// Teclado
// ----------------------------------------------------------------
static void br_clamp_scroll(void) {
    int maxs = (br_nlines > br_last_vis) ? (br_nlines - br_last_vis) : 0;
    if (br_scroll > maxs) br_scroll = maxs;
    if (br_scroll < 0)    br_scroll = 0;
}

static void br_url_clear(void) { br_url[0] = 0; br_url_len = 0; br_url_cur = 0; br_url_view = 0; br_url_sel = 0; }

static void br_url_insert(char c) {
    if (br_url_len >= BR_URL_MAX) return;
    for (int i = br_url_len; i > br_url_cur; i--) br_url[i] = br_url[i - 1];
    br_url[br_url_cur++] = c;
    br_url[++br_url_len] = 0;
}

static void br_url_delete(int pos) {
    if (pos < 0 || pos >= br_url_len) return;
    for (int i = pos; i < br_url_len; i++) br_url[i] = br_url[i + 1];
    br_url_len--;
}

int browser_key(int key) {
    if (key == KEY_UP)   { if (br_scroll > 0) br_scroll--; return BR_REDRAW_CONTENT; }
    if (key == KEY_DOWN) { if (br_scroll + br_last_vis < br_nlines) br_scroll++; return BR_REDRAW_CONTENT; }
    if (key == KEY_PGUP) { br_scroll -= 20; if (br_scroll < 0) br_scroll = 0; return BR_REDRAW_CONTENT; }
    if (key == KEY_PGDN) { br_scroll += 20; br_clamp_scroll(); return BR_REDRAW_CONTENT; }

    if (key == '\r' || key == '\n') return br_nav_from_bar();

    if (key == KEY_LEFT)  { if (br_url_sel) { br_url_cur = 0; br_url_sel = 0; } else if (br_url_cur > 0) br_url_cur--; return BR_REDRAW_URL; }
    if (key == KEY_RIGHT) { if (br_url_sel) { br_url_cur = br_url_len; br_url_sel = 0; } else if (br_url_cur < br_url_len) br_url_cur++; return BR_REDRAW_URL; }
    if (key == KEY_HOME)  { br_url_cur = 0; br_url_sel = 0; return BR_REDRAW_URL; }
    if (key == KEY_END)   { br_url_cur = br_url_len; br_url_sel = 0; return BR_REDRAW_URL; }
    if (key == KEY_DEL) {
        if (br_url_sel) br_url_clear(); else br_url_delete(br_url_cur);
        return BR_REDRAW_URL;
    }
    if (key == '\b' || key == 0x7F) {
        if (br_url_sel) br_url_clear();
        else if (br_url_cur > 0) { br_url_delete(br_url_cur - 1); br_url_cur--; }
        return BR_REDRAW_URL;
    }
    if (key >= 32 && key < 127) {
        if (br_url_sel) br_url_clear();
        br_url_insert((char)key);
        return BR_REDRAW_URL;
    }
    return BR_REDRAW_NONE;
}

// ----------------------------------------------------------------
// Desenho
// ----------------------------------------------------------------
#define TB_H      20          // alto da barra: 16 da fonte 8x16 + as bordas do campo
#define BTN_BACK_X 2
#define BTN_FWD_X  18
#define BTN_W      14
#define FIELD_X    34
#define GO_W       20
#define CONTENT_DY (TB_H + 6)          // topo da área de texto relativo a y

// Botao da barra: "<" e ">" viram setinhas; o resto e texto. Desabilitado fica cinza escuro.
static void br_btn(int x, int y, int w, const char *label, int enabled) {
    uint8_t fg = enabled ? UI_TEXT : UI_DIM;
    vga12h_rect(x, y, w, TB_H, UI_TEXT);                    // contorno preto
    ui_bevel(x + 1, y + 1, w - 2, TB_H - 2, UI_BG, 1);
    if (label[0] == '<' || label[0] == '>')
        ui_arrow(x + w / 2, y + TB_H / 2, label[0] == '<' ? 2 : 3, fg);
    else
        vga12h_text_tr(x + (w - vga12h_textpx(label)) / 2, y + TB_H / 2 - 5, label, fg);
}

void browser_draw_url(int x, int y, int w) {
    int gx = x + w - 2 - GO_W;
    int fx = x + FIELD_X;
    int fw = gx - 2 - fx;
    if (fw < 24) fw = 24;

    br_btn(x + BTN_BACK_X, y + 2, BTN_W, "<", br_hist_pos > 0);
    br_btn(x + BTN_FWD_X,  y + 2, BTN_W, ">", br_hist_pos < br_hist_len - 1);
    br_btn(gx, y + 2, GO_W, "Ir", 1);

    int maxc = (fw - 8) / 8;
    if (maxc < 1) maxc = 1;
    if (maxc > 98) maxc = 98;

    if (br_loading || br_status[0]) {
        char t[100]; int n = 0;
        for (; br_status[n] && n < maxc; n++) t[n] = br_status[n];
        t[n] = 0;
        ui_status(fx, y + 2, fw, TB_H, t);                  // carregando: faixa cinza afundada
        return;
    }

    if (br_url_cur < br_url_view) br_url_view = br_url_cur;
    if (br_url_cur - br_url_view >= maxc) br_url_view = br_url_cur - maxc + 1;
    if (br_url_view < 0) br_url_view = 0;

    uint8_t bg = br_url_sel ? UI_ACCENT : UI_FIELD;
    uint8_t fg = br_url_sel ? C_WHITE : C_BLACK;
    ui_field(fx, y + 2, fw, TB_H);                          // campo branco afundado
    if (br_url_sel) vga12h_rect(fx + 2, y + 4, fw - 4, TB_H - 4, bg);
    if (br_url_len == 0) {
        vga12h_mono16(fx + 4, y + 4, "exemplo.org", C_DGRAY, C_WHITE);   // dica em cinza
    } else {
        char t[100]; int n = 0;
        for (int i = br_url_view; br_url[i] && n < maxc; i++) t[n++] = br_url[i];
        t[n] = 0;
        vga12h_mono16(fx + 4, y + 4, t, fg, bg);
    }
    if (!br_url_sel) {
        int cx = fx + 4 + (br_url_cur - br_url_view) * 8;
        if (cx < fx + fw - 3) vga12h_vline(cx, y + 4, 16, C_BLACK);
    }
}

static int br_need_clear = 1;
static int br_shadow_x = -1, br_shadow_y = -1, br_shadow_w = -1;
#define BR_MAX_VISIBLE_ROWS 48
static struct { int valid; int line_idx; } br_shadow[BR_MAX_VISIBLE_ROWS];

// Pagina rolou: em vez de repintar todas as linhas (cada uma mudou de lugar), move as que
// continuam visiveis copiando a VRAM e deixa so as que entraram pro browser_draw_content.
// Chamar ANTES do browser_draw_content, e so quando a janela esta toda a vista (o balloon
// confere): a copia leva junto qualquer coisa que estiver por cima da janela.
void browser_blit_scroll(int x, int y, int w, int h) {
    int cy = y + CONTENT_DY, avail = h - CONTENT_DY - 2, vis = avail / BR_LH;
    if (vis > BR_MAX_VISIBLE_ROWS) vis = BR_MAX_VISIBLE_ROWS;
    if (vis < 1) vis = 1;
    if (br_need_clear || x != br_shadow_x || y != br_shadow_y || w != br_shadow_w) return;   // vai pintar tudo
    if (vis != br_last_vis) return;                      // a altura mudou: pintura normal
    int old = -1;                                        // rolagem de quando foi pintado (pela sombra)
    for (int r = 0; r < vis; r++) {
        if (!br_shadow[r].valid) continue;
        int o = br_shadow[r].line_idx - r;
        if (old < 0) old = o; else if (o != old) return;
    }
    if (old < 0) return;
    br_clamp_scroll();
    int delta = br_scroll - old;                         // > 0: o texto sobe
    int ad = delta < 0 ? -delta : delta;
    if (!delta || ad >= vis) return;
    vga12h_scroll_v(x + 4, cy, w - 8, vis * BR_LH, -delta * BR_LH);
    if (delta > 0) {
        for (int r = 0; r < vis - ad; r++) br_shadow[r] = br_shadow[r + ad];
        for (int r = vis - ad; r < vis; r++) br_shadow[r].valid = 0;
    } else {
        for (int r = vis - 1; r >= ad; r--) br_shadow[r] = br_shadow[r - ad];
        for (int r = 0; r < ad; r++) br_shadow[r].valid = 0;
    }
}

static void br_invalidate_shadow(void) {
    for (int i = 0; i < BR_MAX_VISIBLE_ROWS; i++) br_shadow[i].valid = 0;
    br_need_clear = 1;
}

// Desenha a linha idx em (x, y); w e a largura do conteudo (a linha tem w - 8 de largura).
// O texto sai com fundo opaco, entao o branco so e pintado no que sobra a direita (e so
// quando fresh = 0: logo depois do ui_field o fundo ja esta todo branco).
// O texto nunca passa da area da pagina (janela estreita nao suja a borda nem a rolagem).
static void br_draw_line(int x, int y, int idx, int w, int fresh) {
    const int rw = w - 8;
    const char *s = br_lines[idx];
    uint8_t st = br_line_style[idx];
    if (st == LS_HR) {
        if (!fresh) vga12h_rect(x, y, rw, BR_LH, C_WHITE);
        int len = w - 16; if (len < 8) len = 8;
        vga12h_hline(x, y + 4, len, C_DGRAY);
        return;
    }
    int maxc = (w - 10) / 8;                       // ate a barra de rolagem
    if (maxc < 1) maxc = 1;
    int len = br_sl(s);
    if (len > maxc) len = maxc;
    uint8_t base = (st == LS_HEADING) ? C_BLUE : C_BLACK;
    int nr = br_line_nruns[idx];

    if (nr == 0) {
        char t[BR_LINE_LEN + 1];
        for (int i = 0; i < len; i++) t[i] = s[i];
        t[len] = 0;
        vga12h_mono16(x, y, t, base, C_WHITE);
    } else {
        // Trechos de mesma cor saem numa chamada so (antes era uma por letra)
        int i = 0;
        while (i < len) {
            uint8_t fg, bg; int link;
            int j = i;
            char t[BR_LINE_LEN + 1];
            uint8_t rfg = 0, rbg = 0; int rlink = 0;
            for (; j < len; j++) {
                fg = base; bg = C_WHITE; link = 0;
                for (int r = 0; r < nr; r++) {
                    if (j >= br_line_runs[idx][r].start && j < br_line_runs[idx][r].end) {
                        uint8_t a = br_line_runs[idx][r].attr;
                        if (a & A_BOLD) fg = C_BROWN;
                        if (a & A_CODE) bg = C_LGRAY;
                        if (a & A_LINK) { fg = C_LBLUE; link = 1; }
                    }
                }
                if (j == i) { rfg = fg; rbg = bg; rlink = link; }
                else if (fg != rfg || bg != rbg || link != rlink) break;
                t[j - i] = s[j];
            }
            t[j - i] = 0;
            vga12h_mono16(x + i * 8, y, t, rfg, rbg);
            if (rlink) vga12h_hline(x + i * 8, y + 14, (j - i) * 8, C_LBLUE);
            i = j;
        }
    }
    if (!fresh && len * 8 < rw) vga12h_rect(x + len * 8, y, rw - len * 8, BR_LH, C_WHITE);
}

void browser_draw_content(int x, int y, int w, int h) {
    int cy = y + CONTENT_DY, avail = h - CONTENT_DY - 2, vis = avail / BR_LH;
    if (vis > BR_MAX_VISIBLE_ROWS) vis = BR_MAX_VISIBLE_ROWS;
    if (vis < 1) vis = 1;
    br_last_vis = vis;
    br_clamp_scroll();

    int fresh = 0;                                          // 1 = a moldura acabou de ser pintada (tudo branco)
    if (br_need_clear || x != br_shadow_x || y != br_shadow_y || w != br_shadow_w) {
        fresh = 1;
        ui_field(x, cy - 2, w, avail + 4);                  // moldura afundada da pagina
        for (int i = 0; i < BR_MAX_VISIBLE_ROWS; i++) br_shadow[i].valid = 0;
        br_shadow_x = x; br_shadow_y = y; br_shadow_w = w;
        br_need_clear = 0;
    }

    if (br_nlines == 0) {
        if (!br_loading) vga12h_text_tr(x + 8, cy + 10, "Digite um endereco e pressione Enter", C_DGRAY);
        return;
    }

    for (int row = 0; row < vis; row++) {
        int idx = br_scroll + row;
        int py = cy + row * BR_LH;
        if (idx >= br_nlines) {
            if (br_shadow[row].valid) { vga12h_rect(x + 4, py, w - 8, BR_LH, C_WHITE); br_shadow[row].valid = 0; }
            continue;
        }
        if (br_shadow[row].valid && br_shadow[row].line_idx == idx) continue;
        br_draw_line(x + 4, py, idx, w, fresh);
        br_shadow[row].line_idx = idx; br_shadow[row].valid = 1;
    }

    if (br_nlines > vis) {
        int sx = x + w - 6;
        vga12h_rect(sx, cy, 4, avail, C_LGRAY);
        int th = avail * vis / br_nlines; if (th < 6) th = 6;
        int ty = cy + (avail - th) * br_scroll / (br_nlines - vis);
        vga12h_rect(sx, ty, 4, th, C_DGRAY);
    }
}

static void br_draw_all(int x, int y, int w, int h, int clear) {
    if (clear) vga12h_rect(x, y, w, h, UI_BG);
    browser_draw_url(x, y, w);
    br_invalidate_shadow();
    browser_draw_content(x, y, w, h);
}

void browser_draw(int x, int y, int w, int h)       { br_draw_all(x, y, w, h, 1); }
void browser_draw_on_bg(int x, int y, int w, int h) { br_draw_all(x, y, w, h, 0); }

// ----------------------------------------------------------------
// Mouse
// ----------------------------------------------------------------
int browser_click(int mx, int my, int cx, int cy, int cw, int ch) {
    (void)ch;
    int lx = mx - cx, ly = my - cy;
    if (br_loading) return BR_REDRAW_NONE;

    if (ly >= 2 && ly < 2 + TB_H) {
        int gx = cw - 2 - GO_W;
        if (lx >= BTN_BACK_X && lx < BTN_BACK_X + BTN_W) return br_go_hist(br_hist_pos - 1);
        if (lx >= BTN_FWD_X  && lx < BTN_FWD_X + BTN_W)  return br_go_hist(br_hist_pos + 1);
        if (lx >= gx && lx < gx + GO_W) return br_nav_from_bar();
        if (lx >= FIELD_X && lx < gx - 2) {
            int c = br_url_view + (lx - FIELD_X - 4 + 4) / 8;
            if (c < 0) c = 0;
            if (c > br_url_len) c = br_url_len;
            br_url_cur = c; br_url_sel = 0;
            return BR_REDRAW_URL;
        }
        return BR_REDRAW_NONE;
    }

    int row = (ly - CONTENT_DY) / BR_LH;
    int col = (lx - 4) / 8;
    if (ly < CONTENT_DY || lx < 4 || row < 0 || row >= br_last_vis) return BR_REDRAW_NONE;
    int line = br_scroll + row;
    if (line < 0 || line >= br_nlines) return BR_REDRAW_NONE;

    int link = -1;
    for (int r = 0; r < br_line_nruns[line]; r++) {
        BrRun *run = &br_line_runs[line][r];
        if ((run->attr & A_LINK) && col >= run->start && col < run->end) { link = run->link; break; }
    }
    if (link < 0 || link >= br_nlinks) return BR_REDRAW_NONE;

    char target[BR_URL_MAX + 1];
    if (!br_resolve(br_cur_url, br_links[link], target)) return BR_REDRAW_NONE;
    br_navigate_to(target, 1);
    return BR_REDRAW_FULL;
}
