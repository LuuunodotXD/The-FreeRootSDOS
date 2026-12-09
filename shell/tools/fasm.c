// fasm.c — "FreeRoot Assembler": assembler x86-32 flat, sintaxe Intel.
//
// Gera código para modo protegido 32-bit flat, ring 0 — o mesmo ambiente
// em que o shell executa .bin (carrega em 0x20000, `call *0x20000`).
// Operandos de 16 bits recebem o prefixo 0x66 automaticamente.
//
// Passagens sobre o texto:
//   0) constantes "equ" puras (só números/outros equ); as que usam
//      rótulos ou '$' ficam adiadas;
//   1) calcula endereços de rótulos e valores adiados. Repete até
//      estabilizar quando há equ adiado ou times/resb com rótulos;
//   2) emite bytes, resolve saltos relativos e endereços absolutos.
//
// Registradores: eax..edi (32), ax,cx,dx,bx,sp,bp,si,di (16) e
//   al,cl,dl,bl,ah,ch,dh,bh (8).
//
// Instruções:
//   mov add adc sub sbb cmp and or xor test xchg lea  cmpxchg xadd (486+)
//   lock <instrucao>   prefixo de segmento dentro dos colchetes: [fs:eax+4], [es:edi]
//   inc dec not neg mul imul div idiv cdq cwd cwde cbw
//   shl shr sar rol ror (contagem imediata ou CL)
//   movzx movsx (origem 8/16 bits)   bswap
//   bt bts btr btc  bsf bsr  setCC  cmovCC     (CC: e ne l ge b a s ns p np ...)
//   jmp jCC (todas as condições)  jmp/call reg, [mem] ou seg:offset
//   call ret ret N   loop loope loopne jecxz
//   push pop (inclui segmentos) pushad popad pushfd popfd int iret
//   nop hlt cli sti cld std clc stc leave pause ud2 cpuid rdtsc rdmsr wrmsr
//   lgdt lidt sgdt sidt lldt ltr sldt str invlpg invd wbinvd clts
//   mov seg,r/m  mov r/m,seg  (es cs ss ds fs gs)   mov crN,r32 / r32,crN
//   in out
//   movsb/w/d stosb/w/d lodsb/w/d cmpsb/w/d scasb/w/d insb/w/d outsb/w/d
//   rep/repe/repz/repne/repnz + instrução de string
//
// Otimização de tamanho (padrão ligada; "-O0" na linha de comando desliga):
//   jmp/jCC viram rel8 (2 bytes) quando alcançam, senão rel32;
//   op r/m,imm usa imm8 (83 /n) quando o valor cabe; op eax,imm; mov
//   eax,[abs]; xchg eax,r; shl r,1; push imm8; imul com imm8; test eax,imm.
//   Valores com rótulo (endereços) sempre usam a forma de 32 bits.
//
// Tamanho de memória: byte [x], word [x], dword [x]. Obrigatório quando
// não há registrador para deduzir (mov byte [x], 1; shl word [x], 2).
//
// Diretivas: db dw dd resb equ times align alignb org incbin
// (equ/db/dw/dd/resb valem com ou sem ':' depois do nome).
//   msg:    db "Ola", 10, 'A', 0
//   tab:    dd 1000, msg, start      ; dd aceita rotulos (endereco absoluto)
//   pt:     dw 320, -1
//   buf:    resb 64                  ; reserva 64 bytes zerados no .bin
//   pad:    times 16 db 0xFF         ; repete a instrucao/diretiva N vezes
//           times 512-($-$$) db 0    ; preenche ate o byte 512
//   VGA     equ 0xB8000
//   SCREEN  equ 80*25*2              ; + - * ( ) e outros equ
//   len     equ $ - msg              ; $ = endereco da linha, $$ = inicio
//   TAM     equ fim - inicio         ; diferenca de rotulos (em qualquer ordem)
//   dw gdt_end - gdt - 1             ; rotulos tambem entram em / % << >> & | ^ ~
//   dw gdt & 0xFFFF / db (gdt >> 16) & 0xFF     (valem os enderecos finais)
//   align 16 | align 4, 0 | alignb 8 ; preenche ate o multiplo (nop ou o byte dado)
//   org 0x20000                      ; endereco de carga (antes de qualquer codigo)
//   incbin "dados.bin" [, pula [, tamanho]]
//
// Pre-processador (linhas que comecam com %):
//   %include "outro.asm"
//   %define NOME texto               %undef NOME
//   %ifdef NOME / %ifndef NOME / %else / %endif
//   %macro nome N ... %endmacro      ; parametros %1..%9, %0 = quantos,
//                                    ; rotulos %%x unicos por uso
// Operadores (da menor para a maior precedencia):
//   |   ^   &   << >>   + -   * / % // %%   unario - + ~     ( )
//   / e % sem sinal; // e %% com sinal.
//
// Rotulos locais: ".nome" pertence ao ultimo rotulo global anterior.
//   func1:  ...   .loop: ... jne .loop
//   func2:  ...   .loop: ... jne .loop   ; outro .loop, sem conflito
//   (de fora: jmp func1.loop)  equ nao pode ser local.
//
// Endereçamento: [reg] [reg+disp] [reg-disp] [imm] [rotulo] [rotulo+N]
//   [reg+rotulo] (só registradores de 32 bits, sem índice escalado).
// Imediatos: decimal, 0xHEX, 'A', constante equ, rotulo (= endereco
// absoluto, ja somado a FASM_LOAD_BASE), $, $$ e expressoes com + - * ( ).
// Escapes em strings/chars: \n \r \t \0 \\ \" \'

#include "fasm.h"
#include "fs.h"
#include "fs_disk.h"
#include "vfs.h"
#include "terminal.h"
#include "kmalloc.h"
#include <stdint.h>

// ----------------------------------------------------------------
// Limites
// ----------------------------------------------------------------
#define FASM_MAX_SYMS    128
#define FASM_MAX_OUT     16384
#define FASM_MAX_LINE    160
#define FASM_MAX_OP      64
#define FASM_NAME        64     // nome completo de simbolo (global.local)
#define FASM_MAX_ITER    32     // iteracoes da passagem 1 (equ adiado, saltos)
#define PP_MAX_FILES     16     // fonte principal + %include

// Endereço onde o shell carrega o .bin. Somado ao offset de todo
// rótulo usado como valor absoluto ([rotulo], mov reg, rotulo, push
// rotulo, dd rotulo). Saltos/calls são relativos e não dependem disso.
#define FASM_LOAD_BASE   0x20000u

// ----------------------------------------------------------------
// Símbolos (rótulos e constantes equ)
// ----------------------------------------------------------------
typedef struct {
    char     name[FASM_NAME];
    uint32_t offset;     // rótulo: offset no arquivo | constante: valor
    int      defined;
    int      is_const;   // 1 = equ
    int      pure;       // equ avaliado na passagem 0 (valor final)
    int      iter;       // iteração em que foi definido pela última vez
} Sym;

static Sym syms[FASM_MAX_SYMS];
static int nsyms;

// ----------------------------------------------------------------
// Buffer de saída
// ----------------------------------------------------------------
static uint8_t  out_buf[FASM_MAX_OUT];
static uint32_t out_pos;

// ----------------------------------------------------------------
// Estado global da montagem
// ----------------------------------------------------------------
static int  fasm_error;
static char fasm_errmsg[64];
static int  fasm_errline;

static int  probe_mode;     // 1 = erros só marcam probe_failed (teste de equ)
static int  probe_failed;
static int  cur_iter;       // iteração atual da passagem 1 (-1 = passagem 0)
static int  changed;        // algum símbolo mudou de valor nesta iteração
static int  adaptive;       // há valores que dependem de iteração
static int  unresolved;     // referências a símbolos ainda não definidos
static int  unres_line;
static uint32_t line_pos;   // offset da linha atual (valor de '$')
static int  pos_ok;         // '$' permitido
static int  ev_strict;      // 1 = passagem 2: símbolo indefinido / divisão por 0 são erros
static int  divzero;        // divisão por zero vista na passagem 1 (erro se persistir)
static int  divzero_line, divzero_col;
static uint32_t load_base = FASM_LOAD_BASE;   // endereço de carga (org)

// ---- Registro de erros: até FASM_MAX_ERRS por montagem, um por linha ----
#define FASM_MAX_ERRS    8

typedef struct {
    int  line;                   // linha do texto expandido (0 = nenhuma)
    int  file;                   // 0 = fonte principal, >0 = %include
    int  oline;                  // linha no arquivo de origem
    int  col;                    // 1-based; 0 = sem coluna
    char msg[64];
    char src[FASM_MAX_LINE];     // texto da linha (a fonte some depois)
} ErrRec;

// Mapa linha expandida -> (arquivo, linha original), montado pelo pré-processador
static uint32_t *pp_map;
static uint32_t  pp_nmap;
static char      pp_fname[PP_MAX_FILES][40];
static int       pp_nfiles;

static void map_line(int line, int *file, int *oline) {
    if (pp_map && line >= 1 && (uint32_t)line <= pp_nmap) {
        uint32_t v = pp_map[line-1];
        *file = (int)(v >> 24); *oline = (int)(v & 0xFFFFFFu);
    } else { *file = 0; *oline = line; }
}

static ErrRec errs[FASM_MAX_ERRS];
static int  fasm_nerrs;          // erros registrados
static int  fasm_any;            // houve algum erro na montagem
static int  fasm_toomany;        // estourou o limite: para de montar
static const char *g_src;        // texto fonte (válido durante assemble_source)
static int  ctx_col;             // coluna do erro corrente
static int  ev_base_col;         // coluna do início da string em avaliação (0 = ctx_col)

// Copia a linha 'line' (1-based) do fonte, trocando tabs por espaços.
static void fetch_line(int line, char *dst) {
    const char *p = g_src; int n = 1;
    while (*p && n < line) { if (*p=='\n') n++; p++; }
    int i = 0;
    while (*p && *p!='\n' && *p!='\r' && i < FASM_MAX_LINE-1) {
        dst[i++] = (*p=='\t') ? ' ' : *p;
        p++;
    }
    dst[i] = 0;
}

// fasm_error vale para a linha corrente (os laços o zeram a cada linha);
// fasm_any vale para a montagem inteira.
static void err(int line, const char *msg) {
    if (probe_mode) { probe_failed = 1; return; }
    if (fasm_error) return;                    // só o 1o erro de cada linha
    fasm_error = 1; fasm_any = 1;
    for (int k=0; k<fasm_nerrs; k++) if (errs[k].line==line) return;   // ja registrado
    if (fasm_nerrs >= FASM_MAX_ERRS) { fasm_toomany = 1; return; }
    ErrRec *r = &errs[fasm_nerrs++];
    r->line = line; r->col = ctx_col; r->src[0] = 0;
    map_line(line, &r->file, &r->oline);
    int i = 0;
    for (; msg[i] && i < 63; i++) r->msg[i] = msg[i];
    r->msg[i] = 0;
    if (line > 0 && g_src) fetch_line(line, r->src);
    if (fasm_nerrs == 1) {                     // compat: primeiro erro
        fasm_errline = line;
        for (i=0; r->msg[i]; i++) fasm_errmsg[i] = r->msg[i];
        fasm_errmsg[i] = 0;
    }
}

static void err_at(int line, int col, const char *msg) { ctx_col = col; err(line, msg); }

// Erro do pré-processador: já se sabe o arquivo/linha de origem.
static void pp_rec_error(int file, int oline, const char *msg, const char *srcline) {
    fasm_error = 1; fasm_any = 1;
    if (fasm_nerrs >= FASM_MAX_ERRS) { fasm_toomany = 1; return; }
    ErrRec *r = &errs[fasm_nerrs++];
    r->line = 0; r->file = file; r->oline = oline; r->col = 0;
    int i = 0;
    for (; msg[i] && i < 63; i++) r->msg[i] = msg[i];
    r->msg[i] = 0;
    int k = 0;
    if (srcline) for (; srcline[k] && srcline[k]!='\n' && srcline[k]!='\r' && k < FASM_MAX_LINE-1; k++)
        r->src[k] = srcline[k]=='\t' ? ' ' : srcline[k];
    r->src[k] = 0;
    if (fasm_nerrs == 1) {
        fasm_errline = oline;
        for (i=0; r->msg[i]; i++) fasm_errmsg[i] = r->msg[i];
        fasm_errmsg[i] = 0;
    }
}

// ----------------------------------------------------------------
// Helpers de string
// ----------------------------------------------------------------
static int is_space(char c) { return c==' '||c=='\t'||c=='\r'; }
static int is_digit(char c) { return c>='0'&&c<='9'; }
static int is_alpha(char c) { return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'; }
static int is_alnum(char c) { return is_alpha(c)||is_digit(c); }

static int str_eq(const char *a, const char *b) {
    int i = 0;
    while (a[i] && b[i]) {
        char ca=a[i], cb=b[i];
        if (ca>='A'&&ca<='Z') ca+=32;
        if (cb>='A'&&cb<='Z') cb+=32;
        if (ca!=cb) return 0;
        i++;
    }
    return a[i]==0 && b[i]==0;
}

// prefixo (case-insensitive); pfx deve estar em minúsculas
static int starts_with(const char *s, const char *pfx) {
    for (int i=0; pfx[i]; i++) {
        char a=s[i];
        if (a>='A'&&a<='Z') a+=32;
        if (a!=pfx[i]) return 0;
    }
    return 1;
}

static int strlen_(const char *s) { int n=0; while (s[n]) n++; return n; }

static void copy_str(char *d, const char *s, int max) {
    int i=0; for(; s[i] && i<max-1; i++) d[i]=s[i];
    d[i]=0;
}

// ----------------------------------------------------------------
// Registradores — encoding padrão x86 (campo reg)
// ----------------------------------------------------------------
static const char *reg_names[8]   = { "eax","ecx","edx","ebx","esp","ebp","esi","edi" };
static const char *reg16_names[8] = { "ax","cx","dx","bx","sp","bp","si","di" };
static const char *reg8_names[8]  = { "al","cl","dl","bl","ah","ch","dh","bh" };

static int reg_index(const char *name) {
    for (int i=0;i<8;i++) if (str_eq(name,reg_names[i])) return i;
    return -1;
}
static int reg16_index(const char *name) {
    for (int i=0;i<8;i++) if (str_eq(name,reg16_names[i])) return i;
    return -1;
}
static int reg8_index(const char *name) {
    for (int i=0;i<8;i++) if (str_eq(name,reg8_names[i])) return i;
    return -1;
}
static const char *seg_names[6] = { "es","cs","ss","ds","fs","gs" };

static int seg_index(const char *name) {
    for (int i=0;i<6;i++) if (str_eq(name,seg_names[i])) return i;
    return -1;
}
// "fs:" no comeco de um operando [..] -> byte de prefixo (0 = nao tem)
static int seg_pfx(const char *s) {
    static const uint8_t ob[6] = { 0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65 };
    if (!s[0] || !s[1] || s[2] != ':') return 0;
    char t[3] = { s[0], s[1], 0 };
    int i = seg_index(t);
    return i >= 0 ? ob[i] : 0;
}
// cr0..cr7 -> número (a validade é conferida onde é usado)
static int cr_index(const char *name) {
    if ((name[0]=='c'||name[0]=='C') && (name[1]=='r'||name[1]=='R') &&
        name[2]>='0' && name[2]<='7' && !name[3]) return name[2]-'0';
    return -1;
}
static int is_reg_name(const char *name) {
    return reg_index(name)>=0 || reg16_index(name)>=0 || reg8_index(name)>=0 ||
           seg_index(name)>=0 || cr_index(name)>=0;
}

// ----------------------------------------------------------------
// Emissão de bytes
// ----------------------------------------------------------------
static void emit8(uint8_t b) {
    if (out_pos < FASM_MAX_OUT) out_buf[out_pos] = b;
    out_pos++;
}
static void emit16(uint32_t v) {
    emit8((uint8_t)(v&0xFF));
    emit8((uint8_t)((v>>8)&0xFF));
}
static void emit32(uint32_t v) {
    emit8((uint8_t)(v&0xFF));
    emit8((uint8_t)((v>>8)&0xFF));
    emit8((uint8_t)((v>>16)&0xFF));
    emit8((uint8_t)((v>>24)&0xFF));
}

// ----------------------------------------------------------------
// Tabela de símbolos
// ----------------------------------------------------------------
static int sym_find(const char *name) {
    for (int i=0;i<nsyms;i++) if (str_eq(syms[i].name,name)) return i;
    return -1;
}

// Define rótulo (is_const=0, value=offset) ou constante (is_const=1).
// Redefinir em outra iteração da passagem 1 só atualiza o valor.
static int sym_define(const char *name, uint32_t value, int is_const, int pure, int line) {
    if (is_reg_name(name)) { err(line,"Nome reservado (registrador)"); return -1; }
    int idx = sym_find(name);
    if (idx>=0) {
        Sym *s = &syms[idx];
        if (s->defined) {
            if (s->pure || s->iter==cur_iter || s->is_const!=is_const) {
                err(line,"Simbolo duplicado"); return -1;
            }
            if (s->offset != value) changed = 1;
            s->offset = value; s->iter = cur_iter;
            return idx;
        }
        // referência futura que agora foi definida
        s->offset=value; s->defined=1; s->is_const=is_const;
        s->pure=pure; s->iter=cur_iter;
        return idx;
    }
    if (nsyms>=FASM_MAX_SYMS) { err(line,"Muitos simbolos"); return -1; }
    Sym *s = &syms[nsyms];
    copy_str(s->name, name, FASM_NAME);
    s->offset=value; s->defined=1; s->is_const=is_const; s->pure=pure; s->iter=cur_iter;
    return nsyms++;
}

// Registra uso (referência futura) de um rótulo.
static int sym_use(const char *name, int line) {
    if (sym_find(name)>=0) return 1;
    if (nsyms>=FASM_MAX_SYMS) { err(line,"Muitos simbolos"); return 0; }
    Sym *s = &syms[nsyms];
    copy_str(s->name, name, FASM_NAME);
    s->offset=0; s->defined=0; s->is_const=0; s->pure=0; s->iter=-2;
    nsyms++;
    return 1;
}

// ----------------------------------------------------------------
// Rótulos locais: ".nome" pertence ao último rótulo global definido
// antes dele e vira "global.nome" internamente. Também dá para usar a
// forma completa "global.nome" de qualquer lugar.
// ----------------------------------------------------------------
static char cur_global[32];

static int resolve_name(const char *user, char *out, int line) {
    if (user[0]=='.') {
        if (!cur_global[0]) { err(line,"Rotulo local sem rotulo global antes"); return 0; }
        int n=0;
        for (; cur_global[n]; n++) out[n]=cur_global[n];
        for (int k=0; user[k] && n<FASM_NAME-1; k++) out[n++]=user[k];
        out[n]=0;
        return 1;
    }
    copy_str(out, user, FASM_NAME);
    return 1;
}

// Endereço absoluto de um rótulo na memória (constante: o próprio valor).
static uint32_t sym_addr(int idx) {
    return syms[idx].is_const ? syms[idx].offset : load_base + syms[idx].offset;
}

// n + addr(p) - addr(m). strict: erro se algum símbolo não estiver
// definido. Senão conta como "não resolvido" (se count) e usa 0.
static int resolve_syms(const char *p, const char *m, uint32_t n,
                        int line, int strict, int count, uint32_t *out) {
    uint32_t r = n;
    for (int k=0; k<2; k++) {
        const char *nm = k ? m : p;
        if (!nm[0]) continue;
        int idx = sym_find(nm);
        if (idx<0 || !syms[idx].defined) {
            if (strict) { err(line,"Rotulo indefinido"); return 0; }
            if (count) { unresolved++; if (!unres_line) unres_line = line; }
            continue;
        }
        if (k) r -= sym_addr(idx); else r += sym_addr(idx);
    }
    *out = r;
    return 1;
}

// ----------------------------------------------------------------
// Avaliador de expressões:  + - * ( ) números 'c' constantes rótulos $ $$
// Até um rótulo somado e um subtraído (fim - inicio = constante).
// ----------------------------------------------------------------
typedef struct {
    uint32_t n;                  // parte numérica
    int      has_sym;            // sym ou nsym presentes
    char     sym[FASM_NAME];     // rótulo somado
    char     nsym[FASM_NAME];    // rótulo subtraído
} Val;

typedef struct {
    const char *s;
    int         i;
    int         line;
    int         allow_label;     // 0 = só constantes
} Ev;

static void ev_ws(Ev *e) { while (is_space(e->s[e->i])) e->i++; }

// Erro do avaliador: coluna exata quando a string tem posição conhecida.
static void ev_err(Ev *e, const char *msg) {
    if (ev_base_col) ctx_col = ev_base_col + e->i;
    err(e->line, msg);
}
static int  ev_expr(Ev *e, Val *out);

static void val_init(Val *v) { v->n=0; v->has_sym=0; v->sym[0]=0; v->nsym[0]=0; }
static void val_fix(Val *v)  { v->has_sym = (v->sym[0] || v->nsym[0]); }

// a = a + b (sub=0) ou a - b (sub=1); cada lado tem no máximo um rótulo.
static int val_combine(Val *a, const Val *b, int sub, int line) {
    const char *bp = sub ? b->nsym : b->sym;
    const char *bm = sub ? b->sym  : b->nsym;
    if ((a->sym[0]  && bp[0]) || (a->nsym[0] && bm[0])) {
        err(line,"Rotulos demais na expressao"); return 0;
    }
    if (bp[0]) copy_str(a->sym,  bp, FASM_NAME);
    if (bm[0]) copy_str(a->nsym, bm, FASM_NAME);
    if (a->sym[0] && a->nsym[0] && str_eq(a->sym, a->nsym)) { a->sym[0]=0; a->nsym[0]=0; }
    a->n = sub ? a->n - b->n : a->n + b->n;
    val_fix(a);
    return 1;
}

// Resolve os rótulos de v para um número (operações que não são + e -).
// O valor depende do endereço final: na passagem 1 vale o da iteração
// anterior e a montagem repete até estabilizar.
static int val_fold(Ev *e, Val *v) {
    if (!v->has_sym) return 1;
    uint32_t r;
    if (!resolve_syms(v->sym, v->nsym, v->n, e->line, ev_strict, 1, &r)) return 0;
    if (!ev_strict) adaptive = 1;
    v->n = r; v->sym[0] = 0; v->nsym[0] = 0; v->has_sym = 0;
    return 1;
}

// Lê um caractere (com escape) de s[*i]. -1 = fim/escape inválido.
static int get_char(const char *s, int *i) {
    unsigned char c = (unsigned char)s[*i];
    if (!c) return -1;
    (*i)++;
    if (c != '\\') return c;
    c = (unsigned char)s[*i];
    if (!c) return -1;
    (*i)++;
    switch (c) {
        case 'n':  return 10;
        case 'r':  return 13;
        case 't':  return 9;
        case '0':  return 0;
        case '\\': return '\\';
        case '"':  return '"';
        case '\'': return '\'';
        default:   return -1;
    }
}

static int ev_number(Ev *e, uint32_t *out) {
    const char *s = e->s; int i = e->i; uint32_t v = 0;
    if (s[i]=='0' && (s[i+1]=='x'||s[i+1]=='X')) {
        i += 2; int any = 0;
        for (;;) {
            char c = s[i]; int d;
            if (c>='0'&&c<='9') d=c-'0';
            else if (c>='a'&&c<='f') d=c-'a'+10;
            else if (c>='A'&&c<='F') d=c-'A'+10;
            else break;
            v = v*16 + (uint32_t)d; i++; any = 1;
        }
        if (!any) { ev_err(e,"Numero hex invalido"); return 0; }
    } else {
        while (is_digit(s[i])) { v = v*10 + (uint32_t)(s[i]-'0'); i++; }
    }
    if (is_alnum(s[i])) { ev_err(e,"Numero invalido"); return 0; }
    e->i = i; *out = v;
    return 1;
}

static int ev_factor(Ev *e, Val *out) {
    ev_ws(e);
    char c = e->s[e->i];
    val_init(out);

    if (c=='-') {
        e->i++;
        Val v; if (!ev_factor(e,&v)) return 0;
        out->n = 0u - v.n;                       // -(p - m) = m - p
        copy_str(out->sym,  v.nsym, FASM_NAME);
        copy_str(out->nsym, v.sym,  FASM_NAME);
        val_fix(out);
        return 1;
    }
    if (c=='+') { e->i++; return ev_factor(e,out); }
    if (c=='~') {
        e->i++;
        Val v; if (!ev_factor(e,&v)) return 0;
        if (!val_fold(e,&v)) return 0;
        val_init(out); out->n = ~v.n;
        return 1;
    }
    if (c=='(') {
        e->i++;
        if (!ev_expr(e,out)) return 0;
        ev_ws(e);
        if (e->s[e->i]!=')') { ev_err(e,"Faltou ')'"); return 0; }
        e->i++;
        return 1;
    }
    if (c=='$') {                                // $ = esta linha, $$ = início
        if (!pos_ok) { ev_err(e,"'$' nao permitido aqui"); return 0; }
        e->i++;
        if (e->s[e->i]=='$') { e->i++; out->n = load_base; }
        else                   out->n = load_base + line_pos;
        return 1;
    }
    if (c=='\'') {
        e->i++;
        int v = get_char(e->s, &e->i);
        if (v<0 || e->s[e->i]!='\'') { ev_err(e,"Literal de caractere invalido"); return 0; }
        e->i++;
        out->n = (uint32_t)v;
        return 1;
    }
    if (is_digit(c)) return ev_number(e, &out->n);

    if (is_alpha(c) || c=='.') {
        char id[FASM_NAME]; int n = 0;
        // ".local" | "nome" | "global.local"
        for (int part=0; part<2; part++) {
            if (e->s[e->i]=='.' && (part==1 || c=='.')) {
                if (!is_alpha(e->s[e->i+1])) { ev_err(e,"Nome de rotulo invalido"); return 0; }
                id[n++] = e->s[e->i++];
            } else if (part==1) break;
            while (is_alnum(e->s[e->i])) {
                if (n>=FASM_NAME-1) { ev_err(e,"Nome longo demais"); return 0; }
                id[n++] = e->s[e->i++];
            }
            if (c=='.') break;
        }
        id[n] = 0;
        if (is_reg_name(id)) { ev_err(e,"Registrador nao permitido aqui"); return 0; }
        if (id[0]!='.') {
            int idx = sym_find(id);
            if (idx>=0 && syms[idx].is_const) {
                // no teste de equ puro, constante adiada ainda não vale
                if (probe_mode && !syms[idx].pure) { ev_err(e,"equ adiado"); return 0; }
                out->n = syms[idx].offset;
                return 1;
            }
        }
        if (!e->allow_label) { ev_err(e,"Nome nao e constante equ"); return 0; }
        char full[FASM_NAME];
        if (!resolve_name(id, full, e->line)) return 0;
        if (!sym_use(full, e->line)) return 0;
        copy_str(out->sym, full, FASM_NAME);
        val_fix(out);
        return 1;
    }
    ev_err(e,"Expressao invalida");
    return 0;
}

// Operação não linear (tudo menos + e -): os rótulos viram números.
//   op: * / % D(//) M(%%) L(<<) R(>>) & | ^
static int ev_binop(Ev *e, Val *a, const Val *b0, int op) {
    Val b = *b0;
    if (!val_fold(e, a) || !val_fold(e, &b)) return 0;
    uint32_t x = a->n, y = b.n, r = 0;
    switch (op) {
        case '*': r = x * y; break;
        case '&': r = x & y; break;
        case '|': r = x | y; break;
        case '^': r = x ^ y; break;
        case 'L': r = (y >= 32) ? 0 : (x << y); break;
        case 'R': r = (y >= 32) ? 0 : (x >> y); break;
        case '/': case '%': case 'D': case 'M':
            if (y == 0) {
                if (ev_strict || probe_mode) { ev_err(e, "Divisao por zero"); return 0; }
                if (!divzero) {
                    divzero = 1; divzero_line = e->line;
                    divzero_col = ev_base_col ? ev_base_col + e->i : ctx_col;
                }
                r = 0;
            } else if (op == '/') r = x / y;
            else if (op == '%') r = x % y;
            else {
                int32_t sx = (int32_t)x, sy = (int32_t)y;
                if (sy == -1) r = (op == 'D') ? (0u - x) : 0;     // evita INT_MIN / -1
                else          r = (uint32_t)((op == 'D') ? (sx / sy) : (sx % sy));
            }
            break;
    }
    a->n = r;
    return 1;
}

static int ev_term(Ev *e, Val *out) {                 // * / % // %%
    if (!ev_factor(e,out)) return 0;
    for (;;) {
        ev_ws(e);
        char c = e->s[e->i];
        int op;
        if (c=='*') { op = '*'; e->i++; }
        else if (c=='/') {
            if (e->s[e->i+1]=='/') { op = 'D'; e->i += 2; } else { op = '/'; e->i++; }
        } else if (c=='%') {
            if (e->s[e->i+1]=='%') { op = 'M'; e->i += 2; } else { op = '%'; e->i++; }
        } else return 1;
        Val r; if (!ev_factor(e,&r)) return 0;
        if (!ev_binop(e, out, &r, op)) return 0;
    }
}

static int ev_add(Ev *e, Val *out) {                  // + -   (mantém rótulos simbólicos)
    if (!ev_term(e,out)) return 0;
    for (;;) {
        ev_ws(e);
        char op = e->s[e->i];
        if (op!='+' && op!='-') return 1;
        e->i++;
        Val r; if (!ev_term(e,&r)) return 0;
        if (!val_combine(out, &r, op=='-', e->line)) return 0;
    }
}

static int ev_shift(Ev *e, Val *out) {                // << >>
    if (!ev_add(e,out)) return 0;
    for (;;) {
        ev_ws(e);
        char c = e->s[e->i];
        if ((c!='<' && c!='>') || e->s[e->i+1]!=c) return 1;
        e->i += 2;
        Val r; if (!ev_add(e,&r)) return 0;
        if (!ev_binop(e, out, &r, c=='<' ? 'L' : 'R')) return 0;
    }
}

static int ev_and(Ev *e, Val *out) {                  // &
    if (!ev_shift(e,out)) return 0;
    for (;;) {
        ev_ws(e);
        if (e->s[e->i]!='&') return 1;
        e->i++;
        Val r; if (!ev_shift(e,&r)) return 0;
        if (!ev_binop(e, out, &r, '&')) return 0;
    }
}

static int ev_xor(Ev *e, Val *out) {                  // ^
    if (!ev_and(e,out)) return 0;
    for (;;) {
        ev_ws(e);
        if (e->s[e->i]!='^') return 1;
        e->i++;
        Val r; if (!ev_and(e,&r)) return 0;
        if (!ev_binop(e, out, &r, '^')) return 0;
    }
}

static int ev_expr(Ev *e, Val *out) {                 // |   (menor precedência)
    if (!ev_xor(e,out)) return 0;
    for (;;) {
        ev_ws(e);
        if (e->s[e->i]!='|') return 1;
        e->i++;
        Val r; if (!ev_xor(e,&r)) return 0;
        if (!ev_binop(e, out, &r, '|')) return 0;
    }
}

// Avalia a string inteira (sem lixo no final).
static int eval_all(const char *s, int line, int allow_label, Val *out) {
    Ev e = { s, 0, line, allow_label };
    if (!ev_expr(&e, out)) return 0;
    ev_ws(&e);
    if (s[e.i]) {
        if (ev_base_col) ctx_col = ev_base_col + e.i;
        err(line,"Texto inesperado apos expressao");
        return 0;
    }
    return 1;
}

// Resolve o valor numérico de uma expressão com rótulos.
static int val_resolve(const Val *v, int line, int strict, int count, uint32_t *out) {
    return resolve_syms(v->sym, v->nsym, v->n, line, strict, count, out);
}

// ----------------------------------------------------------------
// Tokenizer de linha
// ----------------------------------------------------------------
typedef struct {
    char mnem[16];
    char op1[FASM_MAX_OP];
    char op2[FASM_MAX_OP];
    char op3[FASM_MAX_OP];
    char label[32];
    char args[FASM_MAX_LINE];   // texto cru depois do mnemônico (db/resb/equ/times)
    int  lcol, mcol, acol;      // colunas (1-based): rótulo, mnemônico, args
    int  ocol1, ocol2, ocol3;   // colunas dos operandos
} Line;

// Linha em montagem: permite apontar o erro para o operando certo.
static const Line *g_ln;

static void ctx_for(const char *s) {
    ev_base_col = 0;
    if (!g_ln) return;
    if      (s == g_ln->op1) ctx_col = g_ln->ocol1;
    else if (s == g_ln->op2) ctx_col = g_ln->ocol2;
    else if (s == g_ln->op3) ctx_col = g_ln->ocol3;
}

// Copia um operando sem espaços (exceto dentro de aspas), parando em
// ',' fora de colchetes/aspas ou no fim da linha.
static int copy_operand(const char *b, int *pp, char *dst, int max, int lineno, int col_off) {
    int p=*pp, n=0, depth=0; char q=0;
    while (b[p]) {
        char c=b[p];
        if (q) {
            if (c=='\\' && b[p+1]) {
                if (n+2>=max) { err_at(lineno,col_off+p+1,"Operando longo demais"); return 0; }
                dst[n++]=c; dst[n++]=b[p+1]; p+=2; continue;
            }
            if (c==q) q=0;
        } else {
            if (c=='"'||c=='\'') q=c;
            else if (c=='[') depth++;
            else if (c==']') depth--;
            else if (c==','&&depth<=0) break;
            else if (is_space(c)) { p++; continue; }
        }
        if (n+1>=max) { err_at(lineno,col_off+p+1,"Operando longo demais"); return 0; }
        dst[n++]=c; p++;
    }
    dst[n]=0; *pp=p;
    return 1;
}

static void set_label(Line *ln, const char *buf, int s, int e, int lineno, int col_off) {
    if (e-s>31) { err_at(lineno,col_off+s+1,"Nome longo demais"); return; }
    int i=0; for (int j=s;j<e;j++) ln->label[i++]=buf[j];
    ln->label[i]=0;
    ln->lcol = col_off + s + 1;
}

static int is_data_directive(const char *w) {
    return str_eq(w,"db") || str_eq(w,"dw") || str_eq(w,"dd") ||
           str_eq(w,"resb") || str_eq(w,"equ");
}

// diretivas cujo texto de argumentos é lido cru (sem separar operandos)
static int is_raw_directive(const char *w) {
    return is_data_directive(w) || str_eq(w,"times") || str_eq(w,"align") ||
           str_eq(w,"alignb") || str_eq(w,"org");
}

// col_off: deslocamento das colunas (linha de um times começa no meio da linha)
static void parse_line(const char *raw, Line *ln, int lineno, int col_off) {
    ln->mnem[0]=0; ln->op1[0]=0; ln->op2[0]=0; ln->op3[0]=0;
    ln->label[0]=0; ln->args[0]=0;
    ln->lcol=ln->mcol=ln->acol=ln->ocol1=ln->ocol2=ln->ocol3=0;

    // Remove comentário (';' fora de aspas)
    char buf[FASM_MAX_LINE];
    int bi=0; char q=0;
    for (int i=0; raw[i] && bi<FASM_MAX_LINE-1; i++) {
        char c=raw[i];
        if (q) {
            if (c=='\\' && raw[i+1] && bi<FASM_MAX_LINE-2) {
                buf[bi++]=c; buf[bi++]=raw[++i]; continue;
            }
            if (c==q) q=0;
        } else if (c=='"'||c=='\'') q=c;
        else if (c==';') break;
        buf[bi++]=c;
    }
    buf[bi]=0;

    int p=0;
    while (is_space(buf[p])) p++;
    if (!buf[p]) return;

    if (is_alpha(buf[p]) || buf[p]=='.') {
        int s=p;
        if (buf[p]=='.') p++;
        while (is_alnum(buf[p])) p++;
        int e=p;
        if (buf[s]=='.' && e-s==1) { err_at(lineno,col_off+s+1,"Nome de rotulo invalido"); return; }
        if (buf[p]==':') {
            set_label(ln, buf, s, e, lineno, col_off);
            if (fasm_error) return;
            p++;
            while (is_space(buf[p])) p++;
            if (!buf[p]) return;
        } else {
            // "nome equ/db/dw/dd/resb ..." sem dois-pontos
            int t=p;
            while (is_space(buf[t])) t++;
            int t0=t;
            char w[8]; int wi=0;
            while (is_alnum(buf[t]) && wi<7) w[wi++]=buf[t++];
            w[wi]=0;
            if (!is_alnum(buf[t]) && is_data_directive(w)) {
                set_label(ln, buf, s, e, lineno, col_off);
                if (fasm_error) return;
                p=t0;
            } else {
                p=s;
            }
        }
    }

    int mstart=p;
    int mi=0;
    while (is_alnum(buf[p]) && mi<15) ln->mnem[mi++]=buf[p++];
    ln->mnem[mi]=0;
    if (mi==0 || is_alnum(buf[p])) { err_at(lineno,col_off+mstart+1,"Sintaxe invalida"); return; }
    ln->mcol = col_off + mstart + 1;
    while (is_space(buf[p])) p++;

    // texto cru dos argumentos (usado por db/resb/equ/times)
    ln->acol = col_off + p + 1;
    int ai=0;
    while (buf[p+ai] && ai<FASM_MAX_LINE-1) { ln->args[ai]=buf[p+ai]; ai++; }
    while (ai>0 && is_space(ln->args[ai-1])) ai--;
    ln->args[ai]=0;

    if (!buf[p]) return;
    if (is_raw_directive(ln->mnem)) return;

    // Operandos
    ln->ocol1 = col_off + p + 1;
    if (!copy_operand(buf,&p,ln->op1,FASM_MAX_OP,lineno,col_off)) return;
    if (buf[p]==',') {
        p++;
        while (is_space(buf[p])) p++;
        ln->ocol2 = col_off + p + 1;
        if (!copy_operand(buf,&p,ln->op2,FASM_MAX_OP,lineno,col_off)) return;
        if (buf[p]==',') {
            p++;
            while (is_space(buf[p])) p++;
            ln->ocol3 = col_off + p + 1;
            if (!copy_operand(buf,&p,ln->op3,FASM_MAX_OP,lineno,col_off)) return;
            if (buf[p]==',') { err_at(lineno,col_off+p+1,"Operandos demais"); return; }
        }
    }
}

// ----------------------------------------------------------------
// Pré-processador: %include, %define/%undef, %ifdef/%ifndef/%else/%endif,
// %macro/%endmacro e incbin. Gera um texto expandido (kmalloc) e um mapa
// linha expandida -> (arquivo, linha original) para as mensagens de erro.
// Linhas de macro apontam para o local da chamada.
// ----------------------------------------------------------------
#define PP_MAX_MACROS  32
#define PP_MAX_DEFS    48
#define PP_MAX_BINS    8
#define PP_MAX_DEPTH   8          // %include aninhado
#define PP_MAX_XDEPTH  6          // macro chamando macro
#define PP_MAX_SRC     (192u*1024u)
#define PP_LINE        256
#define PP_MAX_PARAMS  9
#define PP_PARAM_LEN   64
#define PP_MAX_COND    16

typedef struct { char *buf; uint32_t len, cap; } Sb;

typedef struct { char name[32]; int nparams; char *body; } Macro;
typedef struct { char name[32]; char val[96]; } Def;
typedef struct { const uint8_t *data; uint32_t size; void *rel; } Bin;
typedef struct { int active, taken, parent, file, oline; } Cond;

static Sb       pp_out;                     // texto expandido
static uint32_t pp_cmap;                    // capacidade de pp_map
static Macro    pp_macros[PP_MAX_MACROS];  static int pp_nmacros;
static Def      pp_defs[PP_MAX_DEFS];      static int pp_ndefs;
static Bin      pp_bins[PP_MAX_BINS];      static int pp_nbins;
static Cond     pp_cond[PP_MAX_COND];      static int pp_ncond;
static int      pp_failed;
static uint32_t pp_uniq;

static int      pp_defining, pp_def_live, pp_def_file, pp_def_oline, pp_def_n;
static char     pp_def_name[32];
static Sb       pp_mbody;

// buffers estáticos por nível (nada grande na pilha do kernel)
static char     pp_ibuf[PP_MAX_DEPTH][PP_LINE];
static char     pp_xbuf[PP_MAX_XDEPTH][PP_LINE];
static char     pp_xargs[PP_MAX_XDEPTH][PP_MAX_PARAMS][PP_PARAM_LEN];
static int      pp_xn[PP_MAX_XDEPTH];
static char     pp_ebuf[PP_LINE];           // linha final (após %define)
static char     pp_tbuf[PP_LINE];

static void pp_error(int file, int oline, const char *msg, const char *src) {
    pp_failed = 1;
    pp_rec_error(file, oline, msg, src);
}

// ---- buffer de texto crescente (sem realloc) ----
static int sb_put(Sb *b, const char *s, uint32_t n) {
    if (b->len + n + 1 > b->cap) {
        uint32_t nc = b->cap ? b->cap : 1024;
        while (nc < b->len + n + 1) nc *= 2;
        if (nc > PP_MAX_SRC + 1024) return 0;
        char *nb = (char *)kmalloc(nc);
        if (!nb) return 0;
        for (uint32_t i=0; i<b->len; i++) nb[i] = b->buf[i];
        if (b->buf) kfree(b->buf);
        b->buf = nb; b->cap = nc;
    }
    for (uint32_t i=0; i<n; i++) b->buf[b->len + i] = s[i];
    b->len += n;
    b->buf[b->len] = 0;
    return 1;
}

static void sb_free(Sb *b) {
    if (b->buf) kfree(b->buf);
    b->buf = 0; b->len = 0; b->cap = 0;
}

static int map_push(uint32_t v) {
    if (pp_nmap >= pp_cmap) {
        uint32_t nc = pp_cmap ? pp_cmap * 2 : 256;
        if (nc > 65536) return 0;
        uint32_t *n = (uint32_t *)kmalloc(nc * 4);
        if (!n) return 0;
        for (uint32_t i=0; i<pp_nmap; i++) n[i] = pp_map[i];
        if (pp_map) kfree(pp_map);
        pp_map = n; pp_cmap = nc;
    }
    pp_map[pp_nmap++] = v;
    return 1;
}

static void pp_free(void) {
    sb_free(&pp_out);
    sb_free(&pp_mbody);
    if (pp_map) kfree(pp_map);
    pp_map = 0; pp_nmap = 0; pp_cmap = 0;
    for (int i=0; i<pp_nmacros; i++) if (pp_macros[i].body) kfree(pp_macros[i].body);
    pp_nmacros = 0; pp_ndefs = 0;
    for (int i=0; i<pp_nbins; i++) vfs_release(pp_bins[i].rel);
    pp_nbins = 0;
}

static int pp_cur_active(void) { return pp_ncond == 0 || pp_cond[pp_ncond-1].active; }

static void pp_emit(const char *text, int file, int oline) {
    int n = 0; while (text[n]) n++;
    if (!sb_put(&pp_out, text, (uint32_t)n) || !sb_put(&pp_out, "\n", 1) ||
        !map_push(((uint32_t)file << 24) | ((uint32_t)oline & 0xFFFFFFu)))
        pp_error(file, oline, "Sem memoria ou fonte expandido grande demais", text);
}

// ---- %define ----
static int pp_find_def(const char *name, int len) {
    for (int i=0; i<pp_ndefs; i++) {
        int k = 0;
        while (k < len && pp_defs[i].name[k] && pp_defs[i].name[k] == name[k]) k++;
        if (k == len && !pp_defs[i].name[k]) return i;
    }
    return -1;
}

static Macro *pp_find_macro(const char *name, int len) {
    char t[32];
    if (len <= 0 || len >= 32) return 0;
    for (int k=0; k<len; k++) t[k] = name[k];
    t[len] = 0;
    for (int i=0; i<pp_nmacros; i++) if (str_eq(pp_macros[i].name, t)) return &pp_macros[i];
    return 0;
}

// Substitui nomes definidos por %define (fora de aspas, nomes inteiros).
// Devolve 0 se estourar o buffer.
static int pp_apply_defs(char *line, int max) {
    if (pp_ndefs == 0) return 1;
    for (int round=0; round<4; round++) {
        int o = 0, changed = 0; char q = 0;
        for (int i=0; line[i]; ) {
            char c = line[i];
            if (q) {
                if (c=='\\' && line[i+1]) {
                    if (o+2 >= max) return 0;
                    pp_tbuf[o++] = c; pp_tbuf[o++] = line[i+1]; i += 2; continue;
                }
                if (c==q) q = 0;
                if (o+1 >= max) return 0;
                pp_tbuf[o++] = c; i++; continue;
            }
            if (c=='"' || c=='\'') { q = c; if (o+1 >= max) return 0; pp_tbuf[o++] = c; i++; continue; }
            if (c==';') {                                 // resto é comentário
                while (line[i]) { if (o+1 >= max) return 0; pp_tbuf[o++] = line[i++]; }
                break;
            }
            if (is_alpha(c)) {
                int s = i;
                while (is_alnum(line[i])) i++;
                int d = (s > 0 && line[s-1]=='.') ? -1 : pp_find_def(line + s, i - s);
                if (d >= 0) {
                    for (int k=0; pp_defs[d].val[k]; k++) {
                        if (o+1 >= max) return 0;
                        pp_tbuf[o++] = pp_defs[d].val[k];
                    }
                    changed = 1;
                } else {
                    for (int k=s; k<i; k++) { if (o+1 >= max) return 0; pp_tbuf[o++] = line[k]; }
                }
                continue;
            }
            if (o+1 >= max) return 0;
            pp_tbuf[o++] = c; i++;
        }
        pp_tbuf[o] = 0;
        for (int k=0; k<=o; k++) line[k] = pp_tbuf[k];
        if (!changed) break;
    }
    return 1;
}

// ---- macros ----
// Troca %0..%9 e %%nome na linha do corpo. -1 = erro.
static int pp_subst_body(const char *src, int len, char *out, int max, int x, uint32_t id) {
    int o = 0;
    for (int i=0; i<len; i++) {
        char c = src[i];
        if (c=='%' && i+1 < len) {
            char d = src[i+1];
            if (d >= '0' && d <= '9') {
                int k = d - '0';
                i++;
                if (k == 0) {
                    if (o+1 >= max) return -1;
                    out[o++] = (char)('0' + pp_xn[x]);
                } else {
                    if (k > pp_xn[x]) return -2;
                    for (const char *a = pp_xargs[x][k-1]; *a; a++) {
                        if (o+1 >= max) return -1;
                        out[o++] = *a;
                    }
                }
                continue;
            }
            if (d=='%' && i+2 < len && is_alpha(src[i+2])) {     // %%rotulo -> __m<id>_rotulo
                char t[16]; int tn = 0;
                t[tn++]='_'; t[tn++]='_'; t[tn++]='m';
                char dg[12]; int dn = 0; uint32_t v = id;
                if (v == 0) dg[dn++] = '0';
                while (v) { dg[dn++] = (char)('0' + v%10); v /= 10; }
                while (dn) t[tn++] = dg[--dn];
                t[tn++]='_';
                for (int k=0; k<tn; k++) { if (o+1 >= max) return -1; out[o++] = t[k]; }
                i += 1;                                           // pula o 2o '%'
                continue;
            }
        }
        if (o+1 >= max) return -1;
        out[o++] = c;
    }
    out[o] = 0;
    return o;
}

static void pp_line(const char *raw, int file, int oline, int depth, int x);
static void pp_text(const char *text, int file, int depth, int xbase);

// Chamada de macro: separa argumentos e processa o corpo linha a linha.
static void pp_expand(Macro *m, const char *args, const char *raw, int file, int oline, int depth, int x) {
    if (x >= PP_MAX_XDEPTH) { pp_error(file, oline, "Macros aninhadas demais (recursao?)", raw); return; }

    int na = 0;
    const char *a = args;
    while (is_space(*a)) a++;
    if (*a && *a != ';') {
        for (;;) {
            if (na >= PP_MAX_PARAMS) { pp_error(file, oline, "Macro com argumentos demais (max 9)", raw); return; }
            int n = 0, depthb = 0; char q = 0;
            while (*a) {
                char c = *a;
                if (q) { if (c==q) q = 0; }
                else if (c=='"' || c=='\'') q = c;
                else if (c=='[' || c=='(') depthb++;
                else if (c==']' || c==')') depthb--;
                else if ((c==',' && depthb<=0) || c==';') break;
                if (n+1 >= PP_PARAM_LEN) { pp_error(file, oline, "Argumento de macro longo demais", raw); return; }
                pp_xargs[x][na][n++] = c;
                a++;
            }
            while (n > 0 && is_space(pp_xargs[x][na][n-1])) n--;
            pp_xargs[x][na][n] = 0;
            na++;
            if (*a == ',') { a++; while (is_space(*a)) a++; continue; }
            break;
        }
    }
    if (na != m->nparams) {
        char msg[64]; int k = 0;
        const char *t1 = "Macro espera ";
        while (*t1) msg[k++] = *t1++;
        msg[k++] = (char)('0' + m->nparams);
        const char *t2 = m->nparams == 1 ? " argumento" : " argumentos";
        while (*t2) msg[k++] = *t2++;
        msg[k] = 0;
        pp_error(file, oline, msg, raw);
        return;
    }
    pp_xn[x] = na;
    uint32_t id = ++pp_uniq;

    const char *b = m->body;
    while (b && *b && !pp_failed) {
        int n = 0;
        while (b[n] && b[n] != '\n') n++;
        int r = pp_subst_body(b, n, pp_xbuf[x], PP_LINE, x, id);
        if (r == -2) { pp_error(file, oline, "Macro usa parametro que nao recebeu", raw); return; }
        if (r < 0)   { pp_error(file, oline, "Linha da macro longa demais", raw); return; }
        pp_line(pp_xbuf[x], file, oline, depth, x + 1);
        b += n;
        if (*b == '\n') b++;
    }
}

// ---- incbin ----
// "label: incbin "arq", a, b" -> "label: incbin N, a, b"
static int pp_incbin(const char *raw, const char *kw_start, const char *after, int file, int oline) {
    const char *p = after;
    while (is_space(*p)) p++;
    char name[96]; int n = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"' && n < 95) name[n++] = *p++;
        if (*p != '"') { pp_error(file, oline, "incbin: faltou fechar aspas", raw); return 0; }
        p++;
    } else {
        while (*p && !is_space(*p) && *p != ',' && *p != ';' && n < 95) name[n++] = *p++;
    }
    name[n] = 0;
    if (!n) { pp_error(file, oline, "incbin exige o nome do arquivo", raw); return 0; }

    char path[128];
    if (vfs_default_ext(name, "bin", path, sizeof path) < 0) { pp_error(file, oline, "incbin: nome invalido", raw); return 0; }
    if (pp_nbins >= PP_MAX_BINS) { pp_error(file, oline, "incbin: arquivos demais (max 8)", raw); return 0; }
    const uint8_t *d; uint32_t sz; void *rel;
    int rc = vfs_load(path, &d, &sz, &rel);
    if (rc < 0) { pp_error(file, oline, "incbin: arquivo nao encontrado", raw); return 0; }
    if (sz > FASM_MAX_OUT) {
        vfs_release(rel);
        pp_error(file, oline, "incbin: arquivo maior que o limite (16 KB)", raw);
        return 0;
    }
    int idx = pp_nbins++;
    pp_bins[idx].data = d; pp_bins[idx].size = sz; pp_bins[idx].rel = rel;

    // monta a linha reescrita em pp_ebuf
    int o = 0;
    for (const char *c = raw; c < kw_start && o < PP_LINE-1; c++) pp_ebuf[o++] = *c;
    const char *kw = "incbin ";
    while (*kw && o < PP_LINE-1) pp_ebuf[o++] = *kw++;
    char dg[8]; int dn = 0; int v = idx;
    if (v == 0) dg[dn++] = '0';
    while (v) { dg[dn++] = (char)('0' + v%10); v /= 10; }
    while (dn && o < PP_LINE-1) pp_ebuf[o++] = dg[--dn];
    while (*p && o < PP_LINE-1) pp_ebuf[o++] = *p++;
    pp_ebuf[o] = 0;
    return 1;
}

// ---- diretivas % ----
static void pp_directive(const char *p, const char *raw, int file, int oline, int depth, int x) {
    char w[16]; int n = 0;
    while (is_alnum(p[n]) && n < 15) { w[n] = p[n]; n++; }
    w[n] = 0;
    if (is_alnum(p[n])) { pp_error(file, oline, "Diretiva % desconhecida", raw); return; }
    const char *rest = p + n;
    while (is_space(*rest)) rest++;

    // dentro de %macro só %endmacro é interpretado
    if (pp_defining) {
        if (str_eq(w, "endmacro")) {
            if (pp_def_live) {
                Macro *m = &pp_macros[pp_nmacros++];
                for (int k=0; k<32; k++) m->name[k] = pp_def_name[k];
                m->nparams = pp_def_n;
                m->body = pp_mbody.buf;          // passa a posse do texto
                pp_mbody.buf = 0; pp_mbody.len = 0; pp_mbody.cap = 0;
            } else {
                sb_free(&pp_mbody);
            }
            pp_defining = 0;
        } else if (pp_def_live) {
            if (!sb_put(&pp_mbody, raw, (uint32_t)((int)strlen_(raw))) || !sb_put(&pp_mbody, "\n", 1))
                pp_error(file, oline, "Macro grande demais", raw);
        }
        return;
    }

    // ---- condicionais
    if (str_eq(w, "ifdef") || str_eq(w, "ifndef")) {
        char nm[32]; int k = 0;
        while (is_alnum(rest[k]) && k < 31) { nm[k] = rest[k]; k++; }
        nm[k] = 0;
        if (!k) { pp_error(file, oline, "%ifdef/%ifndef exige um nome", raw); return; }
        if (pp_ncond >= PP_MAX_COND) { pp_error(file, oline, "%if aninhado demais", raw); return; }
        int def = pp_find_def(nm, k) >= 0 || pp_find_macro(nm, k) != 0;
        int cond = str_eq(w, "ifdef") ? def : !def;
        int parent = pp_cur_active();
        Cond *c = &pp_cond[pp_ncond++];
        c->parent = parent; c->active = parent && cond; c->taken = !parent || cond;
        c->file = file; c->oline = oline;
        return;
    }
    if (str_eq(w, "else")) {
        if (pp_ncond == 0) { pp_error(file, oline, "%else sem %ifdef", raw); return; }
        Cond *c = &pp_cond[pp_ncond-1];
        c->active = c->parent && !c->taken;
        c->taken = 1;
        return;
    }
    if (str_eq(w, "endif")) {
        if (pp_ncond == 0) { pp_error(file, oline, "%endif sem %ifdef", raw); return; }
        pp_ncond--;
        return;
    }

    if (str_eq(w, "macro")) {                      // começa a definição (mesmo inativa, p/ pular)
        pp_defining = 1; pp_def_live = pp_cur_active();
        pp_def_file = file; pp_def_oline = oline;
        sb_free(&pp_mbody);
        if (!pp_def_live) return;
        int k = 0;
        while (is_alnum(rest[k]) && k < 31) { pp_def_name[k] = rest[k]; k++; }
        pp_def_name[k] = 0;
        if (!k) { pp_error(file, oline, "%macro exige um nome", raw); return; }
        const char *q = rest + k;
        while (is_space(*q)) q++;
        int np = 0;
        if (*q) {
            if (*q < '0' || *q > '9' || (q[1] && !is_space(q[1]) && q[1] != ';')) {
                pp_error(file, oline, "%macro: numero de parametros invalido (0 a 9)", raw); return;
            }
            np = *q - '0';
        }
        pp_def_n = np;
        if (pp_nmacros >= PP_MAX_MACROS) { pp_error(file, oline, "Macros demais (max 32)", raw); return; }
        if (pp_find_macro(pp_def_name, k)) { pp_error(file, oline, "Macro ja definida", raw); return; }
        return;
    }
    if (str_eq(w, "endmacro")) { pp_error(file, oline, "%endmacro sem %macro", raw); return; }

    if (!pp_cur_active()) return;                  // o resto só vale em região ativa

    if (str_eq(w, "define")) {
        char nm[32]; int k = 0;
        while (is_alnum(rest[k]) && k < 31) { nm[k] = rest[k]; k++; }
        nm[k] = 0;
        if (!k || !is_alpha(nm[0])) { pp_error(file, oline, "%define exige um nome", raw); return; }
        const char *v = rest + k;
        while (is_space(*v)) v++;
        int vl = 0; char q = 0;
        char val[96];
        while (v[vl] && vl < 95) {
            char c = v[vl];
            if (q) { if (c==q) q = 0; }
            else if (c=='"' || c=='\'') q = c;
            else if (c==';') break;
            val[vl] = c; vl++;
        }
        while (vl > 0 && is_space(val[vl-1])) vl--;
        val[vl] = 0;
        int d = pp_find_def(nm, k);
        if (d < 0) {
            if (pp_ndefs >= PP_MAX_DEFS) { pp_error(file, oline, "%define demais (max 48)", raw); return; }
            d = pp_ndefs++;
            for (int i=0; i<=k; i++) pp_defs[d].name[i] = nm[i];
        }
        for (int i=0; i<=vl; i++) pp_defs[d].val[i] = val[i];
        return;
    }
    if (str_eq(w, "undef")) {
        char nm[32]; int k = 0;
        while (is_alnum(rest[k]) && k < 31) { nm[k] = rest[k]; k++; }
        nm[k] = 0;
        int d = pp_find_def(nm, k);
        if (d >= 0) { pp_defs[d] = pp_defs[pp_ndefs-1]; pp_ndefs--; }
        return;
    }
    if (str_eq(w, "include")) {
        if (depth + 1 >= PP_MAX_DEPTH) { pp_error(file, oline, "%include aninhado demais", raw); return; }
        char name[96]; int k = 0;
        const char *q = rest;
        if (*q == '"') {
            q++;
            while (*q && *q != '"' && k < 95) name[k++] = *q++;
            if (*q != '"') { pp_error(file, oline, "%include: faltou fechar aspas", raw); return; }
        } else {
            while (*q && !is_space(*q) && *q != ';' && k < 95) name[k++] = *q++;
        }
        name[k] = 0;
        if (!k) { pp_error(file, oline, "%include exige o nome do arquivo", raw); return; }
        char path[128];
        if (vfs_default_ext(name, "asm", path, sizeof path) < 0) { pp_error(file, oline, "%include: nome invalido", raw); return; }
        if (pp_nfiles >= PP_MAX_FILES) { pp_error(file, oline, "Arquivos demais (max 16)", raw); return; }
        const uint8_t *d; uint32_t sz; void *rel;
        int rc = vfs_load(path, &d, &sz, &rel);
        if (rc < 0) { pp_error(file, oline, "Include nao encontrado", raw); return; }
        int fid = pp_nfiles++;
        { int i = 0; for (; name[i] && i < 39; i++) pp_fname[fid][i] = name[i]; pp_fname[fid][i] = 0; }
        pp_text((const char *)d, fid, depth + 1, x);
        vfs_release(rel);
        return;
    }

    pp_error(file, oline, "Diretiva % desconhecida", raw);
}

// ---- uma linha de fonte ----
static void pp_line(const char *raw, int file, int oline, int depth, int x) {
    if (pp_failed) return;
    const char *p = raw;
    while (is_space(*p)) p++;

    if (*p == '%' && is_alpha(p[1])) { pp_directive(p + 1, raw, file, oline, depth, x); return; }
    if (pp_defining) {                              // corpo de %macro: guarda a linha crua
        if (pp_def_live &&
            (!sb_put(&pp_mbody, raw, (uint32_t)strlen_(raw)) || !sb_put(&pp_mbody, "\n", 1)))
            pp_error(file, oline, "Macro grande demais", raw);
        return;
    }
    if (!pp_cur_active()) return;

    // [rotulo:] palavra
    const char *q = p;
    int has_label = 0;
    if (is_alpha(*q) || *q == '.') {
        const char *t = q;
        if (*t == '.') t++;
        while (is_alnum(*t)) t++;
        if (*t == ':') { has_label = 1; q = t + 1; while (is_space(*q)) q++; }
    }
    const char *w = q, *we = q;
    while (is_alnum(*we)) we++;
    int wl = (int)(we - w);

    if (wl > 0) {
        Macro *m = pp_find_macro(w, wl);
        if (m) {
            if (has_label) {                        // o rótulo fica numa linha só dele
                char lb[48]; int n = 0;
                for (const char *c = p; c < q && n < 47; c++) lb[n++] = *c;
                while (n > 0 && is_space(lb[n-1])) n--;
                lb[n] = 0;
                pp_emit(lb, file, oline);
            }
            pp_expand(m, we, raw, file, oline, depth, x);
            return;
        }
    }

    int is_incbin = (wl == 6 && starts_with(w, "incbin"));
    if (is_incbin) {
        if (!pp_incbin(raw, w, we, file, oline)) return;
    } else {
        int n = 0;
        while (raw[n] && n < PP_LINE-1) { pp_ebuf[n] = raw[n]; n++; }
        pp_ebuf[n] = 0;
        if (raw[n]) { pp_error(file, oline, "Linha longa demais", raw); return; }
    }
    if (!pp_apply_defs(pp_ebuf, PP_LINE)) { pp_error(file, oline, "Linha longa demais apos %define", raw); return; }
    pp_emit(pp_ebuf, file, oline);
}

// ---- texto inteiro (arquivo principal ou %include) ----
static void pp_text(const char *text, int file, int depth, int xbase) {
    char *lb = pp_ibuf[depth];
    int i = 0, oline = 1;
    while (text[i] && !pp_failed) {
        int n = 0, over = 0;
        while (text[i] && text[i] != '\n') {
            if (n < PP_LINE-1) lb[n++] = text[i]; else over = 1;
            i++;
        }
        lb[n] = 0;
        if (text[i] == '\n') i++;
        if (over) { pp_error(file, oline, "Linha longa demais", lb); break; }
        while (n > 0 && lb[n-1] == '\r') lb[--n] = 0;
        pp_line(lb, file, oline, depth, xbase);
        oline++;
    }
}

// Executa o pré-processamento. Devolve 1 se ok (texto em pp_out).
static int pp_run(const char *src0) {
    pp_out.buf = 0; pp_out.len = 0; pp_out.cap = 0;
    pp_mbody.buf = 0; pp_mbody.len = 0; pp_mbody.cap = 0;
    pp_map = 0; pp_nmap = 0; pp_cmap = 0;
    pp_nmacros = 0; pp_ndefs = 0; pp_nbins = 0; pp_ncond = 0;
    pp_failed = 0; pp_uniq = 0; pp_defining = 0;
    pp_nfiles = 1; pp_fname[0][0] = 0;

    pp_text(src0, 0, 0, 0);

    if (!pp_failed && pp_defining) pp_error(pp_def_file, pp_def_oline, "%macro sem %endmacro", "");
    if (!pp_failed && pp_ncond > 0) pp_error(pp_cond[pp_ncond-1].file, pp_cond[pp_ncond-1].oline, "%ifdef sem %endif", "");
    return !pp_failed;
}

// ----------------------------------------------------------------
// Operando
// ----------------------------------------------------------------
#define OP_NONE  0
#define OP_REG   1    // reg32
#define OP_IMM   2
#define OP_MEM   3
#define OP_REG8  4    // al cl dl bl ah ch dh bh
#define OP_REG16 5    // ax cx dx bx sp bp si di
#define OP_SEG   6    // es cs ss ds fs gs
#define OP_CR    7    // cr0 cr2 cr3 cr4

typedef struct {
    int      kind;
    int      reg;         // registrador (REG/REG8/REG16) ou base da memória (-1 = sem)
    int      idx;         // MEM: registrador de índice (-1 = sem)
    int      scale;       // MEM: 1, 2, 4 ou 8
    int      ptr_size;    // MEM: 0 = não informado, 1/2/4 = byte/word/dword
    uint32_t imm;         // IMM: valor | MEM: deslocamento (parte numérica)
    int      is_sym;      // há rótulo em sym/nsym
    char     sym[FASM_NAME];
    char     nsym[FASM_NAME];
} Operand;

static void op_set_val(Operand *o, const Val *v) {
    o->imm = v->n;
    o->is_sym = v->has_sym;
    copy_str(o->sym,  v->sym,  FASM_NAME);
    copy_str(o->nsym, v->nsym, FASM_NAME);
}

// Posição do próximo '+'/'-' de nível 0 (fora de parênteses/aspas), ou fim.
static int mem_term_end(const char *s, int pos) {
    int depth = 0; char q = 0;
    for (; s[pos]; pos++) {
        char c = s[pos];
        if (q) {
            if (c=='\\' && s[pos+1]) pos++;
            else if (c==q) q = 0;
            continue;
        }
        if (c=='\'' || c=='"') { q = c; continue; }
        if (c=='(') depth++;
        else if (c==')') depth--;
        else if (depth<=0 && (c=='+' || c=='-')) break;
    }
    return pos;
}

// Posição do '*' de nível 0 dentro de um termo, ou -1.
static int mem_find_star(const char *t) {
    int depth = 0; char q = 0;
    for (int i=0; t[i]; i++) {
        char c = t[i];
        if (q) { if (c=='\\' && t[i+1]) i++; else if (c==q) q = 0; continue; }
        if (c=='\'' || c=='"') { q = c; continue; }
        if (c=='(') depth++;
        else if (c==')') depth--;
        else if (depth<=0 && c=='*') return i;
    }
    return -1;
}

// Conteúdo entre colchetes: soma de termos
//   base            reg32
//   índice          reg32*1|2|4|8  (ou 2*reg32)   — um só, sem ESP
//   deslocamento    número, equ, rótulo, 'c', $, expressão, com + e -
// Ex.: [eax] [eax+4] [tabela+ecx*4] [ebx+esi*2+8] [esi+edi] [msg+1] [fim-ini]
static void parse_mem_inner(const char *s, Operand *o, int lineno) {
    o->reg = -1; o->idx = -1; o->scale = 1;
    if (seg_pfx(s)) s += 3;                 // [fs:eax]: o prefixo sai em assemble_line

    char disp[FASM_MAX_OP]; int dn = 0; disp[0] = 0;
    int pos = 0;

    for (;;) {
        int sign = 1;
        if      (s[pos]=='+') pos++;
        else if (s[pos]=='-') { sign = -1; pos++; }

        int end = mem_term_end(s, pos);
        int len = end - pos;
        if (len <= 0) { err(lineno,"Termo vazio no endereco"); return; }
        if (len >= FASM_MAX_OP) { err(lineno,"Endereco longo demais"); return; }
        char term[FASM_MAX_OP];
        for (int k=0; k<len; k++) term[k] = s[pos+k];
        term[len] = 0;

        int star = mem_find_star(term);
        int handled = 0;

        if (star >= 0) {                              // reg*escala ou escala*reg
            char left[FASM_MAX_OP], right[FASM_MAX_OP];
            for (int k=0; k<star; k++) left[k] = term[k];
            left[star] = 0;
            int rl = len - star - 1;
            for (int k=0; k<rl; k++) right[k] = term[star+1+k];
            right[rl] = 0;
            int lr = reg_index(left), rr = reg_index(right);
            if (lr>=0 || rr>=0 || reg16_index(left)>=0 || reg16_index(right)>=0 ||
                reg8_index(left)>=0 || reg8_index(right)>=0) {
                if (lr<0 && rr<0) { err(lineno,"Endereco so com registradores de 32 bits"); return; }
                if (lr>=0 && rr>=0) { err(lineno,"Indice escalado invalido"); return; }
                int r = (lr>=0) ? lr : rr;
                const char *sc = (lr>=0) ? right : left;
                Val v;
                if (!eval_all(sc, lineno, 0, &v)) return;
                if (v.n!=1 && v.n!=2 && v.n!=4 && v.n!=8) { err(lineno,"Escala deve ser 1, 2, 4 ou 8"); return; }
                if (sign < 0)    { err(lineno,"Registrador nao pode ser subtraido"); return; }
                if (o->idx >= 0) { err(lineno,"Registradores demais no endereco"); return; }
                if (r == 4)      { err(lineno,"ESP nao pode ser indice"); return; }
                o->idx = r; o->scale = (int)v.n;
                handled = 1;
            }
        } else {
            int r = reg_index(term);
            if (r >= 0) {                              // registrador sozinho
                if (sign < 0) { err(lineno,"Registrador nao pode ser subtraido"); return; }
                if (o->reg < 0) {
                    o->reg = r;
                } else if (o->idx < 0) {
                    if (r == 4) {                      // ESP só como base
                        if (o->reg == 4) { err(lineno,"ESP nao pode ser indice"); return; }
                        o->idx = o->reg; o->reg = 4;
                    } else {
                        o->idx = r;
                    }
                    o->scale = 1;
                } else { err(lineno,"Registradores demais no endereco"); return; }
                handled = 1;
            } else if (reg16_index(term)>=0 || reg8_index(term)>=0) {
                err(lineno,"Endereco so com registradores de 32 bits"); return;
            }
        }

        if (!handled) {                                // faz parte do deslocamento
            if (dn + len + 2 >= FASM_MAX_OP) { err(lineno,"Endereco longo demais"); return; }
            disp[dn++] = (sign < 0) ? '-' : '+';
            for (int k=0; k<len; k++) disp[dn++] = term[k];
            disp[dn] = 0;
        }

        pos = end;
        if (!s[pos]) break;
    }

    if (dn > 0) {
        Val v;
        if (!eval_all(disp, lineno, 1, &v)) return;
        op_set_val(o, &v);
    }
}

static void parse_operand(const char *s, Operand *o, int lineno) {
    ctx_for(s);
    o->kind=OP_NONE; o->reg=-1; o->idx=-1; o->scale=1; o->ptr_size=0; o->imm=0;
    o->is_sym=0; o->sym[0]=0; o->nsym[0]=0;

    if (!s[0]) { err(lineno,"Operando ausente"); return; }

    if      (starts_with(s,"byte["))  { o->ptr_size=1; s+=4; }
    else if (starts_with(s,"word["))  { o->ptr_size=2; s+=4; }
    else if (starts_with(s,"dword[")) { o->ptr_size=4; s+=5; }

    if (s[0] == '[') {
        char inner[FASM_MAX_OP]; int n=0, i=1; char q=0;
        for (; s[i]; i++) {
            char c=s[i];
            if (q) {
                if (c=='\\' && s[i+1]) {
                    if (n+2>=FASM_MAX_OP) { err(lineno,"Endereco longo demais"); return; }
                    inner[n++]=c; inner[n++]=s[++i]; continue;
                }
                if (c==q) q=0;
            } else if (c=='"'||c=='\'') q=c;
            else if (c==']') break;
            if (n+1>=FASM_MAX_OP) { err(lineno,"Endereco longo demais"); return; }
            inner[n++]=c;
        }
        if (s[i]!=']') { err(lineno,"Faltou ']'"); return; }
        if (s[i+1])    { err(lineno,"Texto apos ']'"); return; }
        inner[n]=0;
        o->kind = OP_MEM;
        parse_mem_inner(inner, o, lineno);
        return;
    }
    if (o->ptr_size || starts_with(s,"dword[") || starts_with(s,"word[")) {
        err(lineno,"'byte/word/dword' exige operando [mem]"); return;
    }

    int r = reg_index(s);
    if (r >= 0) { o->kind=OP_REG; o->reg=r; return; }
    r = reg16_index(s);
    if (r >= 0) { o->kind=OP_REG16; o->reg=r; return; }
    r = reg8_index(s);
    if (r >= 0) { o->kind=OP_REG8; o->reg=r; return; }
    r = seg_index(s);
    if (r >= 0) { o->kind=OP_SEG; o->reg=r; return; }
    r = cr_index(s);
    if (r >= 0) {
        if (r!=0 && r!=2 && r!=3 && r!=4) { err(lineno,"Use cr0, cr2, cr3 ou cr4"); return; }
        o->kind=OP_CR; o->reg=r; return;
    }

    Val v;
    if (!eval_all(s, lineno, 1, &v)) return;
    o->kind = OP_IMM;
    op_set_val(o, &v);
}

static int is_reg_kind(int k) { return k==OP_REG || k==OP_REG8 || k==OP_REG16; }

// Tamanho em bytes (1/2/4) do operando; 0 se desconhecido.
static int op_size(const Operand *o) {
    switch (o->kind) {
        case OP_REG8:  return 1;
        case OP_REG16: return 2;
        case OP_REG:   return 4;
        case OP_MEM:   return o->ptr_size;
        default:       return 0;
    }
}

// Valor do operando. Com rótulo só existe na passagem 2.
static int op_value(const Operand *o, int lineno, int pass2, uint32_t *out) {
    if (!o->is_sym) { *out = o->imm; return 1; }
    if (!pass2)     { *out = 0;      return 1; }
    return resolve_syms(o->sym, o->nsym, o->imm, lineno, 1, 0, out);
}

// Emite um imediato de 1, 2 ou 4 bytes (com checagem de faixa).
static int emit_imm(const Operand *o, int size, int lineno, int pass2) {
    uint32_t v;
    if (!op_value(o, lineno, pass2, &v)) return 0;
    int32_t x = (int32_t)v;
    if (size==1) {
        if (x < -128 || x > 255) { err(lineno,"Imediato maior que 8 bits"); return 0; }
        emit8((uint8_t)v);
    } else if (size==2) {
        if (x < -32768 || x > 65535) { err(lineno,"Imediato maior que 16 bits"); return 0; }
        emit16(v);
    } else {
        emit32(v);
    }
    return 1;
}

// Tamanho explícito do [mem] tem que bater com o do registrador.
static int check_mem_size(const Operand *m, int size, int lineno) {
    if (m->ptr_size && m->ptr_size != size) {
        err(lineno,"Tamanho do [mem] difere do registrador"); return 0;
    }
    return 1;
}

static void pfx(int size) { if (size==2) emit8(0x66); }
static uint8_t opsz(uint8_t base, int size) { return size==1 ? (uint8_t)(base-1) : base; }

// ----------------------------------------------------------------
// ModRM: reg<->reg
// ----------------------------------------------------------------
static void emit_modrm_reg_reg(int reg_field, int rm_reg) {
    emit8((uint8_t)(0xC0 | (reg_field<<3) | rm_reg));
}

// ----------------------------------------------------------------
// ModRM+SIB+disp para operando de memória geral.
// Com rótulo no endereço o disp é sempre disp32 (tamanho fixo entre
// as passagens).
// ----------------------------------------------------------------
static uint8_t sib_ss(int scale) {
    return (uint8_t)(scale==8 ? 3 : scale==4 ? 2 : scale==2 ? 1 : 0);
}

static void emit_modrm_mem(int reg_field, const Operand *m, int lineno, int pass2) {
    int32_t disp = (int32_t)m->imm;
    int force32 = 0;

    if (m->is_sym) {
        force32 = 1;
        uint32_t v = 0;
        if (pass2) {
            if (!resolve_syms(m->sym, m->nsym, m->imm, lineno, 1, 0, &v)) v = 0;
        }
        disp = (int32_t)v;
    }

    int base = m->reg, idx = m->idx;

    if (base < 0) {
        if (idx < 0) {
            // Endereço absoluto: mod=00, rm=101, disp32
            emit8((uint8_t)(0x00 | (reg_field<<3) | 5));
        } else {
            // Só índice: mod=00, rm=100, SIB com base=101 (sem base), disp32
            emit8((uint8_t)(0x00 | (reg_field<<3) | 4));
            emit8((uint8_t)((sib_ss(m->scale)<<6) | (idx<<3) | 5));
        }
        emit32((uint32_t)disp);
        return;
    }

    int mod;
    if (!force32 && disp == 0 && base != 5)       mod = 0;   // EBP exige disp8=0
    else if (!force32 && disp >= -128 && disp <= 127) mod = 1;
    else                                            mod = 2;

    if (idx >= 0 || base == 4) {                    // precisa de SIB
        emit8((uint8_t)((mod<<6) | (reg_field<<3) | 4));
        uint8_t sib = (idx >= 0)
            ? (uint8_t)((sib_ss(m->scale)<<6) | (idx<<3) | base)
            : (uint8_t)(0x20 | base);               // sem índice (ESP como base)
        emit8(sib);
    } else {
        emit8((uint8_t)((mod<<6) | (reg_field<<3) | base));
    }

    if (mod == 1)      emit8((uint8_t)(disp & 0xFF));
    else if (mod == 2) emit32((uint32_t)disp);
}

// r/m genérico: registrador ou memória
static void emit_rm(int reg_field, const Operand *rm, int lineno, int pass2) {
    if (is_reg_kind(rm->kind)) emit_modrm_reg_reg(reg_field, rm->reg);
    else                       emit_modrm_mem(reg_field, rm, lineno, pass2);
}

// ----------------------------------------------------------------
// Escolha de formas curtas. Cada linha do fonte tem um bit "forçada
// longa": uma vez que a forma curta não serviu, a linha fica longa até
// o fim da montagem. Isso só faz as linhas crescerem, então a repetição
// da passagem 1 sempre termina. Fora do limite de linhas = sempre longa.
// ----------------------------------------------------------------
#define FASM_MAX_SITES  8192

static uint8_t site_bits[FASM_MAX_SITES/8];
static int     opt_on = 1;              // 0 = "-O0": só formas longas

static int site_get(int line) {
    if (line <= 0 || line >= FASM_MAX_SITES) return 1;
    return (site_bits[line>>3] >> (line & 7)) & 1;
}
static void site_set(int line) {
    if (line <= 0 || line >= FASM_MAX_SITES) return;
    site_bits[line>>3] |= (uint8_t)(1u << (line & 7));
    if (cur_iter > 0) changed = 1;      // tamanho mudou depois da 1a iteração
}
// 1 = pode usar a forma curta nesta linha.
static int site_short(int lineno, int fits, int pass2) {
    if (!opt_on || site_get(lineno)) return 0;
    if (fits) return 1;
    if (!pass2) site_set(lineno);
    return 0;
}

// Imediato sem rótulo que cabe em 8 bits com sinal (83 /n ib, 6A, 6B).
static int imm_fits8(const Operand *o, int size) {
    if (o->is_sym) return 0;
    int32_t v = (int32_t)o->imm;
    if (v >= -128 && v <= 127) return 1;
    return size==2 && v >= 0xFF80 && v <= 0xFFFF;
}

// Operando de memória só com deslocamento (mov eax,[x] <-> A1/A3).
static int mem_is_abs(const Operand *m) { return m->reg < 0 && m->idx < 0; }

static void emit_moffs(const Operand *m, int lineno, int pass2) {
    uint32_t v = m->imm;
    if (m->is_sym) {
        v = 0;
        if (pass2 && !resolve_syms(m->sym, m->nsym, m->imm, lineno, 1, 0, &v)) v = 0;
    }
    emit32(v);
}

// ----------------------------------------------------------------
// Tabela de instruções aritméticas/lógicas com formato uniforme.
// Versão 8 bits = mesmo opcode com bit 0 zerado (0x89->0x88, 0x03->0x02).
// Versão 16 bits = prefixo 0x66.
// ----------------------------------------------------------------
typedef struct {
    const char *name;
    uint8_t op_rm_r;   // opcode: r/m <- reg   (dest=r/m)
    uint8_t op_r_rm;   // opcode: reg <- r/m    (dest=reg)
    int     ext;       // campo /digit para "81 /ext" (imediato). -1 = mov
} ArithOp;

static const ArithOp arith_ops[] = {
    { "mov", 0x89, 0x8B, -1 },
    { "add", 0x01, 0x03,  0 },
    { "or",  0x09, 0x0B,  1 },
    { "adc", 0x11, 0x13,  2 },
    { "sbb", 0x19, 0x1B,  3 },
    { "and", 0x21, 0x23,  4 },
    { "sub", 0x29, 0x2B,  5 },
    { "xor", 0x31, 0x33,  6 },
    { "cmp", 0x39, 0x3B,  7 },
};

// mov com registradores de segmento e de controle
static void assemble_mov_special(const Operand *a, const Operand *b, int lineno, int pass2) {
    if (a->kind==OP_CR && b->kind==OP_REG) {                 // mov crN, r32
        emit8(0x0F); emit8(0x22); emit_modrm_reg_reg(a->reg, b->reg); return;
    }
    if (a->kind==OP_REG && b->kind==OP_CR) {                 // mov r32, crN
        emit8(0x0F); emit8(0x20); emit_modrm_reg_reg(b->reg, a->reg); return;
    }
    if (a->kind==OP_SEG) {                                   // mov seg, r16|r32|[mem]
        if (a->reg==1) { err(lineno,"mov cs e invalido"); return; }
        if (b->kind==OP_REG16 || b->kind==OP_REG) {
            emit8(0x8E); emit_modrm_reg_reg(a->reg, b->reg);
        } else if (b->kind==OP_MEM) {
            if (b->ptr_size && b->ptr_size!=2) { err(lineno,"mov seg exige word [mem]"); return; }
            emit8(0x8E); emit_modrm_mem(a->reg, b, lineno, pass2);
        } else err(lineno,"mov seg: origem invalida");
        return;
    }
    if (b->kind==OP_SEG) {                                   // mov r16|r32|[mem], seg
        if (a->kind==OP_REG16)      { emit8(0x66); emit8(0x8C); emit_modrm_reg_reg(b->reg, a->reg); }
        else if (a->kind==OP_REG)   { emit8(0x8C); emit_modrm_reg_reg(b->reg, a->reg); }
        else if (a->kind==OP_MEM) {
            if (a->ptr_size && a->ptr_size!=2) { err(lineno,"mov [mem],seg exige word [mem]"); return; }
            emit8(0x8C); emit_modrm_mem(b->reg, a, lineno, pass2);
        } else err(lineno,"mov seg: destino invalido");
        return;
    }
    err(lineno,"mov: combinacao de operandos invalida");
}

static void assemble_arith(const ArithOp *a, Line *ln, int lineno, int pass2) {
    Operand o1, o2;
    parse_operand(ln->op1, &o1, lineno);
    parse_operand(ln->op2, &o2, lineno);
    if (fasm_error) return;
    int k1 = o1.kind, k2 = o2.kind;

    if (k1==OP_SEG || k2==OP_SEG || k1==OP_CR || k2==OP_CR) {
        if (a->ext < 0) assemble_mov_special(&o1, &o2, lineno, pass2);
        else err(lineno,"Registrador de segmento/controle so com mov");
        return;
    }

    int r1 = is_reg_kind(k1), r2 = is_reg_kind(k2);
    int s;

    if (r1 && r2) {                                  // reg, reg
        s = op_size(&o1);
        if (s != op_size(&o2)) { err(lineno,"Tamanhos de operando incompativeis"); return; }
        pfx(s); emit8(opsz(a->op_rm_r, s));
        emit_modrm_reg_reg(o2.reg, o1.reg);
    } else if (r1 && k2==OP_MEM) {                   // reg, [mem]
        s = op_size(&o1);
        if (!check_mem_size(&o2, s, lineno)) return;
        if (opt_on && a->ext < 0 && o1.reg==0 && mem_is_abs(&o2)) {   // mov al/ax/eax,[x]
            pfx(s); emit8(s==1 ? 0xA0 : 0xA1);
            emit_moffs(&o2, lineno, pass2);
            return;
        }
        pfx(s); emit8(opsz(a->op_r_rm, s));
        emit_modrm_mem(o1.reg, &o2, lineno, pass2);
    } else if (k1==OP_MEM && r2) {                   // [mem], reg
        s = op_size(&o2);
        if (!check_mem_size(&o1, s, lineno)) return;
        if (opt_on && a->ext < 0 && o2.reg==0 && mem_is_abs(&o1)) {   // mov [x],al/ax/eax
            pfx(s); emit8(s==1 ? 0xA2 : 0xA3);
            emit_moffs(&o1, lineno, pass2);
            return;
        }
        pfx(s); emit8(opsz(a->op_rm_r, s));
        emit_modrm_mem(o2.reg, &o1, lineno, pass2);
    } else if (r1 && k2==OP_IMM) {                   // reg, imm
        s = op_size(&o1);
        if (a->ext < 0) {                            // mov reg, imm
            pfx(s);
            emit8((uint8_t)((s==1 ? 0xB0 : 0xB8) + o1.reg));
            emit_imm(&o2, s, lineno, pass2);
        } else if (s == 1) {
            if (opt_on && o1.reg==0) {               // op al, imm8
                emit8((uint8_t)((a->ext<<3) | 4));
            } else {
                emit8(0x80);
                emit8((uint8_t)(0xC0 | (a->ext<<3) | o1.reg));
            }
            emit_imm(&o2, 1, lineno, pass2);
        } else {
            int sh = site_short(lineno, imm_fits8(&o2, s), pass2);
            pfx(s);
            if (sh) {                                // 83 /n ib
                emit8(0x83);
                emit8((uint8_t)(0xC0 | (a->ext<<3) | o1.reg));
                emit8((uint8_t)o2.imm);
            } else {
                if (opt_on && o1.reg==0) {           // op ax/eax, imm
                    emit8((uint8_t)((a->ext<<3) | 5));
                } else {
                    emit8(0x81);
                    emit8((uint8_t)(0xC0 | (a->ext<<3) | o1.reg));
                }
                emit_imm(&o2, s, lineno, pass2);
            }
        }
    } else if (k1==OP_MEM && k2==OP_IMM) {           // size [mem], imm
        s = o1.ptr_size;
        if (!s) { err(lineno,"Use byte/word/dword [mem], imm"); return; }
        if (a->ext < 0) {
            pfx(s); emit8(s==1 ? 0xC6 : 0xC7);
            emit_modrm_mem(0, &o1, lineno, pass2);
            emit_imm(&o2, s, lineno, pass2);
        } else if (s == 1) {
            emit8(0x80);
            emit_modrm_mem(a->ext, &o1, lineno, pass2);
            emit_imm(&o2, 1, lineno, pass2);
        } else {
            int sh = site_short(lineno, imm_fits8(&o2, s), pass2);
            pfx(s);
            if (sh) {
                emit8(0x83);
                emit_modrm_mem(a->ext, &o1, lineno, pass2);
                emit8((uint8_t)o2.imm);
            } else {
                emit8(0x81);
                emit_modrm_mem(a->ext, &o1, lineno, pass2);
                emit_imm(&o2, s, lineno, pass2);
            }
        }
    } else {
        err(lineno,"Combinacao de operandos invalida");
    }
}

// test r/m, reg | reg, [mem] | r/m, imm  (afeta só as flags)
static void assemble_test(Line *ln, int lineno, int pass2) {
    Operand a, b;
    parse_operand(ln->op1, &a, lineno);
    parse_operand(ln->op2, &b, lineno);
    if (fasm_error) return;
    int r1 = is_reg_kind(a.kind), r2 = is_reg_kind(b.kind);
    int s;

    if (r1 && r2) {
        s = op_size(&a);
        if (s != op_size(&b)) { err(lineno,"Tamanhos de operando incompativeis"); return; }
        pfx(s); emit8(s==1 ? 0x84 : 0x85);
        emit_modrm_reg_reg(b.reg, a.reg);
    } else if (r1 && b.kind==OP_MEM) {
        s = op_size(&a);
        if (!check_mem_size(&b, s, lineno)) return;
        pfx(s); emit8(s==1 ? 0x84 : 0x85);
        emit_modrm_mem(a.reg, &b, lineno, pass2);
    } else if (a.kind==OP_MEM && r2) {
        s = op_size(&b);
        if (!check_mem_size(&a, s, lineno)) return;
        pfx(s); emit8(s==1 ? 0x84 : 0x85);
        emit_modrm_mem(b.reg, &a, lineno, pass2);
    } else if ((r1 || a.kind==OP_MEM) && b.kind==OP_IMM) {
        s = op_size(&a);
        if (!s) { err(lineno,"Use byte/word/dword [mem], imm"); return; }
        pfx(s);
        if (opt_on && r1 && a.reg==0) {              // test al/ax/eax, imm
            emit8(s==1 ? 0xA8 : 0xA9);
        } else {
            emit8(s==1 ? 0xF6 : 0xF7);
            emit_rm(0, &a, lineno, pass2);
        }
        emit_imm(&b, s, lineno, pass2);
    } else {
        err(lineno,"test: combinacao de operandos invalida");
    }
}

// Grupo unário F6/F7 /ext: mul div idiv neg not imul(1 operando)
static void assemble_unary(int ext, Line *ln, int lineno, int pass2) {
    Operand a; parse_operand(ln->op1, &a, lineno);
    if (fasm_error) return;
    if (ln->op2[0]) { err(lineno,"Operandos demais"); return; }
    int s;
    if (is_reg_kind(a.kind))   s = op_size(&a);
    else if (a.kind==OP_MEM)   s = a.ptr_size ? a.ptr_size : 4;
    else { err(lineno,"Exige registrador ou memoria"); return; }
    pfx(s); emit8(s==1 ? 0xF6 : 0xF7);
    emit_rm(ext, &a, lineno, pass2);
}

// inc / dec  (ext 0 / 1)
static void assemble_incdec(int ext, Line *ln, int lineno, int pass2) {
    Operand a; parse_operand(ln->op1, &a, lineno);
    if (fasm_error) return;
    if (ln->op2[0]) { err(lineno,"Operandos demais"); return; }
    if (a.kind==OP_REG || a.kind==OP_REG16) {
        pfx(op_size(&a));
        emit8((uint8_t)(0x40 + 8*ext + a.reg));
    } else if (a.kind==OP_REG8) {
        emit8(0xFE); emit_modrm_reg_reg(ext, a.reg);
    } else if (a.kind==OP_MEM) {
        int s = a.ptr_size ? a.ptr_size : 4;
        pfx(s); emit8(s==1 ? 0xFE : 0xFF);
        emit_modrm_mem(ext, &a, lineno, pass2);
    } else {
        err(lineno,"inc/dec exige registrador ou memoria");
    }
}

// shl shr sar rol ror : r/m, imm8 | CL    (contagem 1 usa D0/D1)
static void assemble_shift(int ext, Line *ln, int lineno, int pass2) {
    Operand a, b;
    parse_operand(ln->op1, &a, lineno);
    parse_operand(ln->op2, &b, lineno);
    if (fasm_error) return;
    int s;
    if (is_reg_kind(a.kind)) s = op_size(&a);
    else if (a.kind==OP_MEM) {
        s = a.ptr_size;
        if (!s) { err(lineno,"Use byte/word/dword [mem]"); return; }
    } else { err(lineno,"Deslocamento exige registrador ou memoria"); return; }

    if (b.kind==OP_REG8 && b.reg==1) {               // CL
        pfx(s); emit8(s==1 ? 0xD2 : 0xD3);
        emit_rm(ext, &a, lineno, pass2);
    } else if (b.kind==OP_IMM) {
        uint32_t v;
        if (!op_value(&b, lineno, pass2, &v)) return;
        if (v > 255) { err(lineno,"Contagem de deslocamento > 255"); return; }
        int one = !b.is_sym && v == 1;
        if (site_short(lineno, one, pass2)) {
            pfx(s); emit8(s==1 ? 0xD0 : 0xD1);
            emit_rm(ext, &a, lineno, pass2);
        } else {
            pfx(s); emit8(s==1 ? 0xC0 : 0xC1);
            emit_rm(ext, &a, lineno, pass2);
            emit8((uint8_t)v);
        }
    } else {
        err(lineno,"Contagem deve ser imediato ou CL");
    }
}

// movzx / movsx  r32|r16, r8|r16|byte[mem]|word[mem]  (sem tamanho = byte)
static void assemble_movx(int sign, Line *ln, int lineno, int pass2) {
    Operand a, b;
    parse_operand(ln->op1, &a, lineno);
    parse_operand(ln->op2, &b, lineno);
    if (fasm_error) return;
    int dsz = (a.kind==OP_REG) ? 4 : (a.kind==OP_REG16) ? 2 : 0;
    if (!dsz) { err(lineno,"movzx/movsx: destino deve ser reg32 ou reg16"); return; }
    int ssz;
    if      (b.kind==OP_REG8)  ssz = 1;
    else if (b.kind==OP_REG16) ssz = 2;
    else if (b.kind==OP_MEM)   ssz = b.ptr_size ? b.ptr_size : 1;
    else { err(lineno,"movzx/movsx: origem deve ser reg8, reg16 ou [mem]"); return; }
    if (ssz >= dsz) { err(lineno,"movzx/movsx: origem maior que o destino"); return; }
    pfx(dsz);
    emit8(0x0F);
    emit8((uint8_t)((ssz==1 ? 0xB6 : 0xB7) + (sign ? 8 : 0)));
    emit_rm(a.reg, &b, lineno, pass2);
}

// imul r/m | r, r/m | r, imm | r, r/m, imm  (16 e 32 bits)
static void assemble_imul(Line *ln, int lineno, int pass2) {
    if (!ln->op2[0]) { assemble_unary(5, ln, lineno, pass2); return; }
    Operand a, b;
    parse_operand(ln->op1, &a, lineno);
    parse_operand(ln->op2, &b, lineno);
    if (fasm_error) return;
    if (a.kind!=OP_REG && a.kind!=OP_REG16) { err(lineno,"imul: destino deve ser reg16/reg32"); return; }
    int s = op_size(&a);
    if (b.kind==OP_REG8) { err(lineno,"imul: operando de 8 bits nao suportado"); return; }
    if (is_reg_kind(b.kind) && op_size(&b)!=s) { err(lineno,"Tamanhos de operando incompativeis"); return; }
    if (b.kind==OP_MEM && !check_mem_size(&b, s, lineno)) return;

    if (!ln->op3[0]) {
        if (b.kind==OP_IMM) {                        // imul r, imm == imul r, r, imm
            int sh = site_short(lineno, imm_fits8(&b, s), pass2);
            pfx(s); emit8(sh ? 0x6B : 0x69); emit_modrm_reg_reg(a.reg, a.reg);
            if (sh) emit8((uint8_t)b.imm); else emit_imm(&b, s, lineno, pass2);
        } else {
            pfx(s); emit8(0x0F); emit8(0xAF);
            emit_rm(a.reg, &b, lineno, pass2);
        }
    } else {
        Operand c;
        parse_operand(ln->op3, &c, lineno);
        if (fasm_error) return;
        if (c.kind!=OP_IMM) { err(lineno,"imul: 3o operando deve ser imediato"); return; }
        if (b.kind!=OP_MEM && !is_reg_kind(b.kind)) { err(lineno,"imul: 2o operando deve ser reg/[mem]"); return; }
        int sh = site_short(lineno, imm_fits8(&c, s), pass2);
        pfx(s); emit8(sh ? 0x6B : 0x69);
        emit_rm(a.reg, &b, lineno, pass2);
        if (sh) emit8((uint8_t)c.imm); else emit_imm(&c, s, lineno, pass2);
    }
}

// xchg r, r | r, [mem] | [mem], r   (com ax/eax: 90+r)
// xchg (86/87) e, com two=1, cmpxchg (0F B0/B1) e xadd (0F C0/C1): mesma forma r/m, reg
static void assemble_xchg(int op, int two, Line *ln, int lineno, int pass2) {
    Operand a, b;
    parse_operand(ln->op1, &a, lineno);
    parse_operand(ln->op2, &b, lineno);
    if (fasm_error) return;
    int r1 = is_reg_kind(a.kind), r2 = is_reg_kind(b.kind);
    int s;
    if (r1 && r2) {
        s = op_size(&a);
        if (s != op_size(&b)) { err(lineno,"Tamanhos de operando incompativeis"); return; }
        if (!two && opt_on && s >= 2 && (a.reg==0 || b.reg==0)) {
            pfx(s); emit8((uint8_t)(0x90 + (a.reg==0 ? b.reg : a.reg)));
            return;
        }
        pfx(s); if (two) emit8(0x0F); emit8((uint8_t)(op + (s>1)));
        emit_modrm_reg_reg(b.reg, a.reg);
    } else if (!two && r1 && b.kind==OP_MEM) {
        s = op_size(&a);
        if (!check_mem_size(&b, s, lineno)) return;
        pfx(s); emit8((uint8_t)(op + (s>1)));
        emit_modrm_mem(a.reg, &b, lineno, pass2);
    } else if (a.kind==OP_MEM && r2) {
        s = op_size(&b);
        if (!check_mem_size(&a, s, lineno)) return;
        pfx(s); if (two) emit8(0x0F); emit8((uint8_t)(op + (s>1)));
        emit_modrm_mem(b.reg, &a, lineno, pass2);
    } else {
        err(lineno,"combinacao de operandos invalida");
    }
}

static void assemble_line(Line *ln, int lineno, int pass2);

// lock <instrucao>: emite 0xF0 e monta o resto da linha como uma instrucao normal
static void do_lock(Line *ln, int lineno, int pass2) {
    if (!ln->args[0]) { err(lineno,"lock sem instrucao"); return; }
    Line sub;
    parse_line(ln->args, &sub, lineno, ln->acol - 1);
    if (fasm_error) return;
    if (!sub.mnem[0] || sub.label[0] || str_eq(sub.mnem,"lock")) { err(lineno,"lock invalido"); return; }
    emit8(0xF0);
    assemble_line(&sub, lineno, pass2);
    g_ln = ln;
}

// ----------------------------------------------------------------
// Condições (jCC / setCC / cmovCC)
// ----------------------------------------------------------------
static const struct { const char *name; uint8_t cc; } cond_names[] = {
    {"o",0},{"no",1},{"b",2},{"c",2},{"nae",2},{"ae",3},{"nb",3},{"nc",3},
    {"e",4},{"z",4},{"ne",5},{"nz",5},{"be",6},{"na",6},{"a",7},{"nbe",7},
    {"s",8},{"ns",9},{"p",10},{"pe",10},{"np",11},{"po",11},
    {"l",12},{"nge",12},{"ge",13},{"nl",13},{"le",14},{"ng",14},{"g",15},{"nle",15},
};

static int find_cc(const char *s) {
    for (unsigned k=0; k<sizeof(cond_names)/sizeof(cond_names[0]); k++)
        if (str_eq(s, cond_names[k].name)) return cond_names[k].cc;
    return -1;
}

// setCC reg8 | byte [mem]
static void assemble_setcc(int cc, Line *ln, int lineno, int pass2) {
    Operand a; parse_operand(ln->op1, &a, lineno);
    if (fasm_error) return;
    if (ln->op2[0]) { err(lineno,"Operandos demais"); return; }
    if (a.kind==OP_REG8) {
        emit8(0x0F); emit8((uint8_t)(0x90+cc)); emit_modrm_reg_reg(0, a.reg);
    } else if (a.kind==OP_MEM) {
        if (a.ptr_size && a.ptr_size!=1) { err(lineno,"setCC exige byte [mem]"); return; }
        emit8(0x0F); emit8((uint8_t)(0x90+cc));
        emit_modrm_mem(0, &a, lineno, pass2);
    } else err(lineno,"setCC exige reg8 ou byte [mem]");
}

// cmovCC r16|r32, r/m
static void assemble_cmov(int cc, Line *ln, int lineno, int pass2) {
    Operand a, b;
    parse_operand(ln->op1, &a, lineno);
    parse_operand(ln->op2, &b, lineno);
    if (fasm_error) return;
    if (a.kind!=OP_REG && a.kind!=OP_REG16) { err(lineno,"cmovCC: destino deve ser reg16/reg32"); return; }
    int s = op_size(&a);
    if (is_reg_kind(b.kind)) {
        if (op_size(&b)!=s) { err(lineno,"Tamanhos de operando incompativeis"); return; }
    } else if (b.kind==OP_MEM) {
        if (!check_mem_size(&b, s, lineno)) return;
    } else { err(lineno,"cmovCC: origem deve ser reg ou [mem]"); return; }
    pfx(s); emit8(0x0F); emit8((uint8_t)(0x40+cc));
    emit_rm(a.reg, &b, lineno, pass2);
}

// bt bts btr btc : r/m, reg | imm8      (ext = /digit da forma com imediato)
static void assemble_bt(int ext, uint8_t op_reg, Line *ln, int lineno, int pass2) {
    Operand a, b;
    parse_operand(ln->op1, &a, lineno);
    parse_operand(ln->op2, &b, lineno);
    if (fasm_error) return;
    if (!is_reg_kind(a.kind) && a.kind!=OP_MEM) { err(lineno,"bt: 1o operando deve ser reg ou [mem]"); return; }
    if (b.kind==OP_REG || b.kind==OP_REG16) {
        int s = op_size(&b);
        if (a.kind==OP_MEM && !check_mem_size(&a, s, lineno)) return;
        if (is_reg_kind(a.kind) && op_size(&a)!=s) { err(lineno,"Tamanhos de operando incompativeis"); return; }
        pfx(s); emit8(0x0F); emit8(op_reg);
        emit_rm(b.reg, &a, lineno, pass2);
    } else if (b.kind==OP_IMM) {
        int s = op_size(&a);
        if (!s) { err(lineno,"Use word/dword [mem], imm"); return; }
        if (s == 1) { err(lineno,"bt nao tem forma de 8 bits"); return; }
        uint32_t v;
        if (!op_value(&b, lineno, pass2, &v)) return;
        if (v > 255) { err(lineno,"bt: indice > 255"); return; }
        pfx(s); emit8(0x0F); emit8(0xBA);
        emit_rm(ext, &a, lineno, pass2);
        emit8((uint8_t)v);
    } else err(lineno,"bt: 2o operando deve ser reg ou imediato");
}

// bsf / bsr  r16|r32, r/m
static void assemble_bscan(uint8_t op, Line *ln, int lineno, int pass2) {
    Operand a, b;
    parse_operand(ln->op1, &a, lineno);
    parse_operand(ln->op2, &b, lineno);
    if (fasm_error) return;
    if (a.kind!=OP_REG && a.kind!=OP_REG16) { err(lineno,"bsf/bsr: destino deve ser reg16/reg32"); return; }
    int s = op_size(&a);
    if (is_reg_kind(b.kind)) {
        if (op_size(&b)!=s) { err(lineno,"Tamanhos de operando incompativeis"); return; }
    } else if (b.kind==OP_MEM) {
        if (!check_mem_size(&b, s, lineno)) return;
    } else { err(lineno,"bsf/bsr: origem deve ser reg ou [mem]"); return; }
    pfx(s); emit8(0x0F); emit8(op);
    emit_rm(a.reg, &b, lineno, pass2);
}

// lgdt lidt sgdt sidt invlpg : [mem]     (0F 01 /n)
static void assemble_sysmem(int ext, Line *ln, int lineno, int pass2) {
    Operand a; parse_operand(ln->op1, &a, lineno);
    if (fasm_error) return;
    if (ln->op2[0]) { err(lineno,"Operandos demais"); return; }
    if (a.kind!=OP_MEM) { err(lineno,"Exige operando de memoria [x]"); return; }
    emit8(0x0F); emit8(0x01);
    emit_modrm_mem(ext, &a, lineno, pass2);
}

// sldt str lldt ltr : reg16 | word [mem]   (0F 00 /n)
static void assemble_sysreg(int ext, Line *ln, int lineno, int pass2) {
    Operand a; parse_operand(ln->op1, &a, lineno);
    if (fasm_error) return;
    if (ln->op2[0]) { err(lineno,"Operandos demais"); return; }
    if (a.kind==OP_REG16) {
        emit8(0x0F); emit8(0x00); emit_modrm_reg_reg(ext, a.reg);
    } else if (a.kind==OP_MEM) {
        if (a.ptr_size && a.ptr_size!=2) { err(lineno,"Exige word [mem]"); return; }
        emit8(0x0F); emit8(0x00); emit_modrm_mem(ext, &a, lineno, pass2);
    } else err(lineno,"Exige registrador de 16 bits ou word [mem]");
}

// bswap r32
static void assemble_bswap(Line *ln, int lineno) {
    Operand a; parse_operand(ln->op1, &a, lineno);
    if (fasm_error) return;
    if (a.kind!=OP_REG) { err(lineno,"bswap exige reg32"); return; }
    emit8(0x0F); emit8((uint8_t)(0xC8 + a.reg));
}

// jmp / call  seg:offset   (EA / 9A  ptr16:32)
static void assemble_far(int is_call, Line *ln, int lineno, int pass2) {
    const char *op = ln->op1;
    ctx_for(op);
    int c = 0, depth = 0;
    for (; op[c]; c++) {
        if (op[c]=='(') depth++;
        else if (op[c]==')') depth--;
        else if (op[c]==':' && depth<=0) break;
    }
    char left[FASM_MAX_OP];
    if (c >= FASM_MAX_OP) { err(lineno,"Operando longo demais"); return; }
    for (int k=0; k<c; k++) left[k] = op[k];
    left[c] = 0;
    const char *right = op + c + 1;

    Val vs, vo;
    if (!eval_all(left, lineno, 0, &vs)) return;
    if (vs.n > 0xFFFF) { err(lineno,"Seletor maior que 16 bits"); return; }
    if (!eval_all(right, lineno, 1, &vo)) return;
    uint32_t off;
    if (!val_resolve(&vo, lineno, pass2, 0, &off)) return;
    emit8(is_call ? 0x9A : 0xEA);
    emit32(off);
    emit16(vs.n);
}

// ----------------------------------------------------------------
// Diretivas de dados
// ----------------------------------------------------------------

// Avalia um item numérico de db/dw (aceita diferença de rótulos).
// Sem rótulos resolvíveis na passagem 1 o valor provisório é 0.
static int eval_item(Ev *e, int pass2, uint32_t *out) {
    Val v;
    if (!ev_expr(e, &v)) return 0;
    return val_resolve(&v, e->line, pass2, 0, out);
}

// db "texto", 10, 'A', 0, EQU, 1+2 ...
static void do_db(Line *ln, int lineno, int pass2) {
    const char *s = ln->args;
    int i = 0;
    ctx_col = ln->mcol;
    if (!s[0]) { err(lineno,"db sem valores"); return; }
    ev_base_col = ln->acol;

    for (;;) {
        while (is_space(s[i])) i++;
        char q = s[i];
        int is_str = 0;

        if (q=='"') {
            is_str = 1;
        } else if (q=='\'') {
            // 'A' (1 caractere) é número e pode entrar em expressão;
            // 'abc' (0 ou 2+) é string, como no NASM.
            int j=i+1, n=0;
            while (s[j] && s[j]!='\'') {
                if (get_char(s,&j) < 0) { err_at(lineno,ln->acol+j-1,"Escape invalido"); return; }
                n++;
            }
            if (!s[j]) { err_at(lineno,ln->acol+i,"Faltou fechar aspas"); return; }
            is_str = (n != 1);
        }

        if (is_str) {
            i++;
            while (s[i] && s[i]!=q) {
                int c = get_char(s,&i);
                if (c < 0) { err_at(lineno,ln->acol+i-1,"Escape invalido na string"); return; }
                emit8((uint8_t)c);
            }
            if (s[i]!=q) { err_at(lineno,ln->acol+i,"Faltou fechar aspas"); return; }
            i++;
        } else {
            int item = i;
            Ev e = { s, i, lineno, 1 };
            uint32_t v;
            if (!eval_item(&e, pass2, &v)) return;
            i = e.i;
            int32_t x = (int32_t)v;
            if (x < -128 || x > 255) { err_at(lineno,ln->acol+item,"db: valor fora de -128..255"); return; }
            emit8((uint8_t)x);
        }

        while (is_space(s[i])) i++;
        if (s[i]==0) return;
        if (s[i]!=',') { err_at(lineno,ln->acol+i,"db: esperado ','"); return; }
        i++;
    }
}

// dw / dd valor, valor, ...   (dd aceita rótulo = endereço absoluto)
static void do_data(Line *ln, int lineno, int size, int pass2) {
    const char *s = ln->args;
    int i = 0;
    ctx_col = ln->mcol;
    if (!s[0]) { err(lineno,"dw/dd sem valores"); return; }
    ev_base_col = ln->acol;
    for (;;) {
        while (is_space(s[i])) i++;
        if (s[i]=='"') { err_at(lineno,ln->acol+i,"dw/dd nao aceita string"); return; }
        int item = i;
        Ev e = { s, i, lineno, 1 };
        Val v;
        if (!ev_expr(&e,&v)) return;
        i = e.i;
        uint32_t r;
        if (!val_resolve(&v, lineno, pass2, 0, &r)) return;
        if (size==2) {
            int32_t x = (int32_t)r;
            if (x < -32768 || x > 65535) { err_at(lineno,ln->acol+item,"dw: valor fora de -32768..65535"); return; }
            emit16(r);
        } else {
            emit32(r);
        }
        while (is_space(s[i])) i++;
        if (s[i]==0) return;
        if (s[i]!=',') { err_at(lineno,ln->acol+i,"dw/dd: esperado ','"); return; }
        i++;
    }
}

// Contagem para resb/times. Com rótulos o valor pode depender de
// outras linhas: marca a passagem 1 como iterativa.
static int eval_count(Ev *e, int lineno, int pass2, int32_t *out) {
    Val v;
    if (!ev_expr(e, &v)) return 0;
    if (v.has_sym) adaptive = 1;
    uint32_t r;
    if (!val_resolve(&v, lineno, pass2, 1, &r)) return 0;
    *out = (int32_t)r;
    return 1;
}

// resb N — reserva N bytes zerados (N = constante/expressão)
static void do_resb(Line *ln, int lineno, int pass2) {
    Ev e = { ln->args, 0, lineno, 1 };
    int32_t n;
    ctx_col = ln->acol; ev_base_col = ln->acol;
    if (!eval_count(&e, lineno, pass2, &n)) return;
    ev_ws(&e);
    if (ln->args[e.i]) { err_at(lineno,ln->acol+e.i,"Texto inesperado apos expressao"); return; }
    if (n < 0 || n > FASM_MAX_OUT) { err_at(lineno,ln->acol,"resb: tamanho invalido"); return; }
    for (int32_t k=0; k<n; k++) emit8(0);
}

static void assemble_line(Line *ln, int lineno, int pass2);

// times N instrucao-ou-diretiva
static void do_times(Line *ln, int lineno, int pass2) {
    Ev e = { ln->args, 0, lineno, 1 };
    int32_t n;
    ctx_col = ln->acol; ev_base_col = ln->acol;
    if (!eval_count(&e, lineno, pass2, &n)) return;
    ev_ws(&e);
    const char *rest = ln->args + e.i;
    if (!rest[0]) { err_at(lineno,ln->mcol,"times sem instrucao"); return; }
    if (n < 0) { err_at(lineno,ln->acol,"times: contagem negativa"); return; }
    if (n > FASM_MAX_OUT) { err_at(lineno,ln->acol,"times: contagem grande demais"); return; }

    Line sub;
    int off = (ln->acol - 1) + (int)(rest - ln->args);
    parse_line(rest, &sub, lineno, off);
    if (fasm_error) return;
    ctx_col = off + 1;
    if (sub.label[0])             { err(lineno,"Rotulo dentro de times"); return; }
    if (str_eq(sub.mnem,"times")) { err(lineno,"times aninhado nao suportado"); return; }
    if (str_eq(sub.mnem,"equ"))   { err(lineno,"equ dentro de times"); return; }
    if (!sub.mnem[0])             { err(lineno,"times sem instrucao"); return; }

    for (int32_t k=0; k<n; k++) {
        line_pos = out_pos;
        assemble_line(&sub, lineno, pass2);
        if (fasm_error) break;
    }
    g_ln = ln;
}

// org N — endereço de carga (só antes de qualquer código ou dado)
static void do_org(Line *ln, int lineno) {
    ctx_col = ln->acol; ev_base_col = ln->acol;
    Val v;
    if (!ln->args[0]) { err(lineno,"org exige um endereco"); return; }
    if (!eval_all(ln->args, lineno, 0, &v)) return;
    if (out_pos != 0) { err(lineno,"org deve vir antes de qualquer codigo ou dado"); return; }
    load_base = v.n;
}

// align N [, byte] / alignb N — preenche até o próximo múltiplo de N do ENDEREÇO
static void do_align(Line *ln, int lineno, int def_fill) {
    ctx_col = ln->acol; ev_base_col = ln->acol;
    if (!ln->args[0]) { err(lineno,"align exige um valor"); return; }
    Ev e = { ln->args, 0, lineno, 0 };
    Val v, f;
    if (!ev_expr(&e, &v)) return;
    int fill = def_fill;
    ev_ws(&e);
    if (ln->args[e.i]==',') {
        e.i++;
        if (!ev_expr(&e, &f)) return;
        if (f.n > 255) { err_at(lineno, ln->acol + e.i - 1, "align: byte de preenchimento > 255"); return; }
        fill = (int)f.n;
        ev_ws(&e);
    }
    if (ln->args[e.i]) { err_at(lineno, ln->acol + e.i, "Texto inesperado apos expressao"); return; }
    uint32_t n = v.n;
    if (n == 0 || (n & (n-1)) || n > 65536) { err_at(lineno, ln->acol, "align: use potencia de 2 (ate 65536)"); return; }
    uint32_t pad = (n - ((load_base + out_pos) & (n - 1))) & (n - 1);
    for (uint32_t k=0; k<pad; k++) emit8((uint8_t)fill);
}

// incbin IDX [, pula [, tamanho]] — o pré-processador troca o nome pelo índice
static void do_incbin(Line *ln, int lineno) {
    Val v;
    uint32_t skip = 0, cnt;
    ctx_for(ln->op1);
    if (!ln->op1[0] || !eval_all(ln->op1, lineno, 0, &v)) { if (!ln->op1[0]) err(lineno,"incbin exige o nome do arquivo"); return; }
    if (v.n >= (uint32_t)pp_nbins) { err(lineno,"incbin: use incbin \"arquivo\""); return; }
    const Bin *b = &pp_bins[v.n];
    if (ln->op2[0]) {
        ctx_for(ln->op2);
        if (!eval_all(ln->op2, lineno, 0, &v)) return;
        skip = v.n;
        if (skip > b->size) { err(lineno,"incbin: deslocamento alem do fim do arquivo"); return; }
    }
    cnt = b->size - skip;
    if (ln->op3[0]) {
        ctx_for(ln->op3);
        if (!eval_all(ln->op3, lineno, 0, &v)) return;
        if (v.n > cnt) { err(lineno,"incbin: tamanho alem do fim do arquivo"); return; }
        cnt = v.n;
    }
    for (uint32_t k=0; k<cnt; k++) emit8(b->data[skip + k]);
}

// ----------------------------------------------------------------
// Instruções de string (movs/stos/lods/cmps/scas)
// ----------------------------------------------------------------
static const struct { const char *name; uint8_t op; int size; } strops[] = {
    {"movsb",0xA4,1},{"movsw",0xA5,2},{"movsd",0xA5,4},
    {"stosb",0xAA,1},{"stosw",0xAB,2},{"stosd",0xAB,4},
    {"lodsb",0xAC,1},{"lodsw",0xAD,2},{"lodsd",0xAD,4},
    {"cmpsb",0xA6,1},{"cmpsw",0xA7,2},{"cmpsd",0xA7,4},
    {"scasb",0xAE,1},{"scasw",0xAF,2},{"scasd",0xAF,4},
    {"insb",0x6C,1},{"insw",0x6D,2},{"insd",0x6D,4},
    {"outsb",0x6E,1},{"outsw",0x6F,2},{"outsd",0x6F,4},
};

static int find_strop(const char *name) {
    for (unsigned k=0; k<sizeof(strops)/sizeof(strops[0]); k++)
        if (str_eq(name, strops[k].name)) return (int)k;
    return -1;
}

// ----------------------------------------------------------------
// Instruções sem operando (1 ou 2 bytes)
// ----------------------------------------------------------------
static const struct { const char *name; int n; uint8_t b0, b1; } simple_ops[] = {
    {"nop",1,0x90,0}, {"hlt",1,0xF4,0}, {"cld",1,0xFC,0}, {"std",1,0xFD,0},
    {"cli",1,0xFA,0}, {"sti",1,0xFB,0}, {"clc",1,0xF8,0}, {"stc",1,0xF9,0},
    {"cdq",1,0x99,0}, {"cwde",1,0x98,0}, {"cwd",2,0x66,0x99}, {"cbw",2,0x66,0x98},
    {"leave",1,0xC9,0}, {"iret",1,0xCF,0}, {"iretd",1,0xCF,0},
    {"pushad",1,0x60,0}, {"popad",1,0x61,0}, {"pushfd",1,0x9C,0}, {"popfd",1,0x9D,0},
    {"int3",1,0xCC,0}, {"sahf",1,0x9E,0}, {"lahf",1,0x9F,0},
    {"cpuid",2,0x0F,0xA2}, {"rdtsc",2,0x0F,0x31}, {"rdmsr",2,0x0F,0x32},
    {"wrmsr",2,0x0F,0x30}, {"invd",2,0x0F,0x08}, {"wbinvd",2,0x0F,0x09},
    {"clts",2,0x0F,0x06}, {"ud2",2,0x0F,0x0B}, {"pause",2,0xF3,0x90},
};

// loop/jecxz: só rel8
static const struct { const char *name; uint8_t op; } rel8_ops[] = {
    {"loop",0xE2}, {"loope",0xE1}, {"loopz",0xE1},
    {"loopne",0xE0}, {"loopnz",0xE0}, {"jecxz",0xE3},
};

// Offset do alvo de um salto: rótulo, local ou '$'. known=0 quando o
// rótulo ainda não tem endereço (referência futura na 1a iteração).
static int jump_target(const char *op, int lineno, int pass2, uint32_t *target, int *known) {
    ctx_for(op);
    *known = 1;
    if (str_eq(op,"$")) { *target = line_pos; return 1; }
    char full[FASM_NAME];
    if (!resolve_name(op, full, lineno)) return 0;
    if (!pass2) {
        if (!sym_use(full, lineno)) return 0;
        int idx = sym_find(full);
        if (idx>=0 && syms[idx].defined && !syms[idx].is_const) *target = syms[idx].offset;
        else { *target = 0; *known = 0; }
        return 1;
    }
    int idx = sym_find(full);
    if (idx<0 || !syms[idx].defined) { err(lineno,"Rotulo indefinido"); return 0; }
    if (syms[idx].is_const) { err(lineno,"Salto exige rotulo, nao constante"); return 0; }
    *target = syms[idx].offset;
    return 1;
}

// kind: 0 = jmp, 1 = call, 2 = jCC (cc). Usa rel8 quando o alvo alcança.
// A decisão é "grudenta" (site_bits): só passa de curto para longo, então
// a repetição da passagem 1 termina.
static void emit_jump(int kind, int cc, const char *op, int lineno, int pass2) {
    uint32_t target; int known;
    if (!jump_target(op, lineno, pass2, &target, &known)) return;

    int use_short = 0;
    if (kind != 1 && opt_on) {
        adaptive = 1;
        use_short = !site_get(lineno);
        if (use_short && !pass2 && known) {
            int32_t d = (int32_t)(target - (out_pos + 2));
            if (d < -128 || d > 127) { site_set(lineno); use_short = 0; }
        }
    }

    if (use_short) {
        emit8(kind==0 ? 0xEB : (uint8_t)(0x70 + cc));
        if (pass2) {
            int32_t d = (int32_t)(target - (out_pos + 1));
            if (d < -128 || d > 127) { err(lineno,"Salto curto fora de alcance"); return; }
            emit8((uint8_t)d);
        } else {
            emit8(0);
        }
    } else {
        if (kind==0)      emit8(0xE9);
        else if (kind==1) emit8(0xE8);
        else { emit8(0x0F); emit8((uint8_t)(0x80 + cc)); }
        emit32(pass2 ? target - (out_pos + 4) : 0);
    }
}

// porta de in/out: acumulador (al/ax/eax) -> tamanho
static int acc_size(const char *s) {
    if (str_eq(s,"al"))  return 1;
    if (str_eq(s,"ax"))  return 2;
    if (str_eq(s,"eax")) return 4;
    return 0;
}

// ----------------------------------------------------------------
// Codificação de uma linha
// ----------------------------------------------------------------
static void assemble_line(Line *ln, int lineno, int pass2) {
    const char *m = ln->mnem;
    if (!m[0]) return;
    g_ln = ln; ctx_col = ln->mcol;

    if (ln->op3[0] && !str_eq(m,"imul") && !str_eq(m,"incbin")) { err(lineno,"Operandos demais"); return; }

    if (str_eq(m,"equ"))   return;                     // tratado nas passagens 0/1
    if (str_eq(m,"db"))    { do_db(ln, lineno, pass2);       return; }
    if (str_eq(m,"dw"))    { do_data(ln, lineno, 2, pass2);  return; }
    if (str_eq(m,"dd"))    { do_data(ln, lineno, 4, pass2);  return; }
    if (str_eq(m,"resb"))  { do_resb(ln, lineno, pass2);     return; }
    if (str_eq(m,"times")) { do_times(ln, lineno, pass2);    return; }
    if (str_eq(m,"org"))     { do_org(ln, lineno);           return; }
    if (str_eq(m,"align"))   { do_align(ln, lineno, 0x90);   return; }
    if (str_eq(m,"alignb"))  { do_align(ln, lineno, 0);      return; }
    if (str_eq(m,"incbin"))  { do_incbin(ln, lineno);        return; }

    // ---- rep/repe/repz/repne/repnz + string
    if (str_eq(m,"rep") || str_eq(m,"repe") || str_eq(m,"repz") ||
        str_eq(m,"repne") || str_eq(m,"repnz")) {
        int k = find_strop(ln->op1);
        if (k < 0) { err(lineno,"rep exige instrucao de string (movsb, stosd...)"); return; }
        emit8((str_eq(m,"repne") || str_eq(m,"repnz")) ? 0xF2 : 0xF3);
        pfx(strops[k].size);
        emit8(strops[k].op);
        return;
    }
    {
        int k = find_strop(m);
        if (k >= 0) {
            if (ln->op1[0]) { err(lineno,"Operandos demais"); return; }
            pfx(strops[k].size); emit8(strops[k].op); return;
        }
    }

    // ---- sem operandos
    for (unsigned k=0; k<sizeof(simple_ops)/sizeof(simple_ops[0]); k++) {
        if (str_eq(m, simple_ops[k].name)) {
            if (ln->op1[0]) { err(lineno,"Operandos demais"); return; }
            emit8(simple_ops[k].b0);
            if (simple_ops[k].n == 2) emit8(simple_ops[k].b1);
            return;
        }
    }

    if (str_eq(m,"lock")) { do_lock(ln, lineno, pass2); return; }

    // ---- prefixo de segmento: [es:..] [cs:..] [ss:..] [ds:..] [fs:..] [gs:..] (sai antes do opcode)
    {
        const char *ops[3] = { ln->op1, ln->op2, ln->op3 };
        for (int k = 0; k < 3; k++) {
            const char *b = ops[k];
            while (*b && *b != '[') b++;
            if (*b && seg_pfx(b + 1)) { emit8((uint8_t)seg_pfx(b + 1)); break; }
        }
    }

    // ---- ALU: mov add or adc sbb and sub xor cmp
    for (unsigned k=0; k<sizeof(arith_ops)/sizeof(arith_ops[0]); k++) {
        if (str_eq(m, arith_ops[k].name)) { assemble_arith(&arith_ops[k], ln, lineno, pass2); return; }
    }

    if (str_eq(m,"test"))  { assemble_test(ln, lineno, pass2);  return; }
    if (str_eq(m,"xchg"))    { assemble_xchg(0x86, 0, ln, lineno, pass2); return; }
    if (str_eq(m,"cmpxchg")) { assemble_xchg(0xB0, 1, ln, lineno, pass2); return; }
    if (str_eq(m,"xadd"))    { assemble_xchg(0xC0, 1, ln, lineno, pass2); return; }
    if (str_eq(m,"imul"))  { assemble_imul(ln, lineno, pass2);  return; }
    if (str_eq(m,"inc"))   { assemble_incdec(0, ln, lineno, pass2); return; }
    if (str_eq(m,"dec"))   { assemble_incdec(1, ln, lineno, pass2); return; }
    if (str_eq(m,"not"))   { assemble_unary(2, ln, lineno, pass2); return; }
    if (str_eq(m,"neg"))   { assemble_unary(3, ln, lineno, pass2); return; }
    if (str_eq(m,"mul"))   { assemble_unary(4, ln, lineno, pass2); return; }
    if (str_eq(m,"div"))   { assemble_unary(6, ln, lineno, pass2); return; }
    if (str_eq(m,"idiv"))  { assemble_unary(7, ln, lineno, pass2); return; }

    if (str_eq(m,"rol"))   { assemble_shift(0, ln, lineno, pass2); return; }
    if (str_eq(m,"ror"))   { assemble_shift(1, ln, lineno, pass2); return; }
    if (str_eq(m,"shl"))   { assemble_shift(4, ln, lineno, pass2); return; }
    if (str_eq(m,"shr"))   { assemble_shift(5, ln, lineno, pass2); return; }
    if (str_eq(m,"sar"))   { assemble_shift(7, ln, lineno, pass2); return; }

    if (str_eq(m,"movzx")) { assemble_movx(0, ln, lineno, pass2); return; }
    if (str_eq(m,"movsx")) { assemble_movx(1, ln, lineno, pass2); return; }

    // ---- instruções novas: condição, bits, sistema
    if (starts_with(m,"set") && find_cc(m+3) >= 0)  { assemble_setcc(find_cc(m+3), ln, lineno, pass2); return; }
    if (starts_with(m,"cmov") && find_cc(m+4) >= 0) { assemble_cmov(find_cc(m+4), ln, lineno, pass2);  return; }
    if (str_eq(m,"bt"))    { assemble_bt(4, 0xA3, ln, lineno, pass2); return; }
    if (str_eq(m,"bts"))   { assemble_bt(5, 0xAB, ln, lineno, pass2); return; }
    if (str_eq(m,"btr"))   { assemble_bt(6, 0xB3, ln, lineno, pass2); return; }
    if (str_eq(m,"btc"))   { assemble_bt(7, 0xBB, ln, lineno, pass2); return; }
    if (str_eq(m,"bsf"))   { assemble_bscan(0xBC, ln, lineno, pass2); return; }
    if (str_eq(m,"bsr"))   { assemble_bscan(0xBD, ln, lineno, pass2); return; }
    if (str_eq(m,"bswap")) { assemble_bswap(ln, lineno); return; }
    if (str_eq(m,"sgdt"))   { assemble_sysmem(0, ln, lineno, pass2); return; }
    if (str_eq(m,"sidt"))   { assemble_sysmem(1, ln, lineno, pass2); return; }
    if (str_eq(m,"lgdt"))   { assemble_sysmem(2, ln, lineno, pass2); return; }
    if (str_eq(m,"lidt"))   { assemble_sysmem(3, ln, lineno, pass2); return; }
    if (str_eq(m,"invlpg")) { assemble_sysmem(7, ln, lineno, pass2); return; }
    if (str_eq(m,"sldt"))   { assemble_sysreg(0, ln, lineno, pass2); return; }
    if (str_eq(m,"str"))    { assemble_sysreg(1, ln, lineno, pass2); return; }
    if (str_eq(m,"lldt"))   { assemble_sysreg(2, ln, lineno, pass2); return; }
    if (str_eq(m,"ltr"))    { assemble_sysreg(3, ln, lineno, pass2); return; }

    // ---- lea reg32, [mem]
    if (str_eq(m,"lea")) {
        Operand a, b;
        parse_operand(ln->op1, &a, lineno);
        parse_operand(ln->op2, &b, lineno);
        if (fasm_error) return;
        if (a.kind!=OP_REG || b.kind!=OP_MEM) { err(lineno,"lea exige reg32,[mem]"); return; }
        emit8(0x8D);
        emit_modrm_mem(a.reg, &b, lineno, pass2);
        return;
    }

    // ---- jmp/call: seg:offset, reg32, [mem] ou rótulo
    if (str_eq(m,"jmp") || str_eq(m,"call")) {
        int is_call = str_eq(m,"call");
        if (!ln->op1[0]) { err(lineno,"Rotulo esperado"); return; }
        if (ln->op1[0]!='[' && !starts_with(ln->op1,"dword[")) {
            int has_colon = 0;
            for (int c=0; ln->op1[c]; c++) if (ln->op1[c]==':') has_colon = 1;
            if (has_colon) { assemble_far(is_call, ln, lineno, pass2); return; }
        }
        if (reg_index(ln->op1)>=0 || ln->op1[0]=='[' || starts_with(ln->op1,"dword[")) {
            Operand a; parse_operand(ln->op1, &a, lineno);
            if (fasm_error) return;
            if (a.kind==OP_MEM && a.ptr_size && a.ptr_size!=4) { err(lineno,"Salto indireto e de 32 bits"); return; }
            emit8(0xFF);
            emit_rm(is_call ? 2 : 4, &a, lineno, pass2);
            return;
        }
        emit_jump(is_call ? 1 : 0, 0, ln->op1, lineno, pass2);
        return;
    }

    // ---- jCC rótulo (todas as condições)
    if (m[0]=='j' && !str_eq(m,"jecxz")) {
        int cc = find_cc(m+1);
        if (cc >= 0) {
            if (!ln->op1[0]) { err(lineno,"Rotulo esperado"); return; }
            emit_jump(2, cc, ln->op1, lineno, pass2);
            return;
        }
    }

    // ---- loop / loope / loopne / jecxz : rotulo -> rel8
    for (unsigned k=0; k<sizeof(rel8_ops)/sizeof(rel8_ops[0]); k++) {
        if (!str_eq(m, rel8_ops[k].name)) continue;
        if (!ln->op1[0]) { err(lineno,"Rotulo esperado"); return; }
        uint32_t target; int known;
        if (!jump_target(ln->op1, lineno, pass2, &target, &known)) return;
        emit8(rel8_ops[k].op);
        if (pass2) {
            int32_t d = (int32_t)(target - (out_pos + 1));
            if (d < -128 || d > 127) { err(lineno,"Salto curto fora de alcance (+-127)"); return; }
            emit8((uint8_t)d);
        } else {
            emit8(0);
        }
        return;
    }

    // ---- ret | ret imm16
    if (str_eq(m,"ret")) {
        if (!ln->op1[0]) { emit8(0xC3); return; }
        Operand a; parse_operand(ln->op1, &a, lineno);
        if (fasm_error) return;
        if (a.kind!=OP_IMM) { err(lineno,"ret exige imediato"); return; }
        emit8(0xC2);
        emit_imm(&a, 2, lineno, pass2);
        return;
    }

    // ---- in al|ax|eax, dx | imm8
    if (str_eq(m,"in")) {
        int s = acc_size(ln->op1);
        if (!s) { err(lineno,"in exige AL, AX ou EAX como destino"); return; }
        if (str_eq(ln->op2,"dx")) {
            pfx(s); emit8(s==1 ? 0xEC : 0xED);
        } else {
            Operand b; parse_operand(ln->op2, &b, lineno);
            if (fasm_error) return;
            uint32_t port;
            if (b.kind!=OP_IMM) { err(lineno,"in exige DX ou imediato 8-bit"); return; }
            if (!op_value(&b, lineno, pass2, &port)) return;
            if (port > 255) { err(lineno,"Porta > 255: use DX"); return; }
            pfx(s); emit8(s==1 ? 0xE4 : 0xE5);
            emit8((uint8_t)port);
        }
        return;
    }

    // ---- out dx | imm8, al|ax|eax
    if (str_eq(m,"out")) {
        int s = acc_size(ln->op2);
        if (!s) { err(lineno,"out exige AL, AX ou EAX como origem"); return; }
        if (str_eq(ln->op1,"dx")) {
            pfx(s); emit8(s==1 ? 0xEE : 0xEF);
        } else {
            Operand a; parse_operand(ln->op1, &a, lineno);
            if (fasm_error) return;
            uint32_t port;
            if (a.kind!=OP_IMM) { err(lineno,"out exige DX ou imediato 8-bit"); return; }
            if (!op_value(&a, lineno, pass2, &port)) return;
            if (port > 255) { err(lineno,"Porta > 255: use DX"); return; }
            pfx(s); emit8(s==1 ? 0xE6 : 0xE7);
            emit8((uint8_t)port);
        }
        return;
    }

    // ---- push reg32 | imm32 | mem32
    if (str_eq(m,"push")) {
        Operand a; parse_operand(ln->op1, &a, lineno);
        if (fasm_error) return;
        if (a.kind==OP_REG) {
            emit8((uint8_t)(0x50+a.reg));
        } else if (a.kind==OP_MEM) {
            if (a.ptr_size && a.ptr_size!=4) { err(lineno,"push so de 32 bits"); return; }
            emit8(0xFF);
            emit_modrm_mem(6, &a, lineno, pass2);
        } else if (a.kind==OP_IMM) {
            int sh = site_short(lineno, imm_fits8(&a, 4), pass2);
            emit8(sh ? 0x6A : 0x68);
            if (sh) emit8((uint8_t)a.imm); else emit_imm(&a, 4, lineno, pass2);
        } else if (a.kind==OP_SEG) {
            static const uint8_t push_seg[6][2] = {{0x06,0},{0x0E,0},{0x16,0},{0x1E,0},{0x0F,0xA0},{0x0F,0xA8}};
            if (push_seg[a.reg][1]) emit8(push_seg[a.reg][0]), emit8(push_seg[a.reg][1]);
            else emit8(push_seg[a.reg][0]);
        } else { err(lineno,"Operando invalido para push"); }
        return;
    }

    // ---- pop reg32 | mem32
    if (str_eq(m,"pop")) {
        Operand a; parse_operand(ln->op1, &a, lineno);
        if (fasm_error) return;
        if (a.kind==OP_REG) {
            emit8((uint8_t)(0x58+a.reg));
        } else if (a.kind==OP_MEM) {
            if (a.ptr_size && a.ptr_size!=4) { err(lineno,"pop so de 32 bits"); return; }
            emit8(0x8F);
            emit_modrm_mem(0, &a, lineno, pass2);
        } else if (a.kind==OP_SEG) {
            static const uint8_t pop_seg[6][2] = {{0x07,0},{0,0},{0x17,0},{0x1F,0},{0x0F,0xA1},{0x0F,0xA9}};
            if (a.reg==1) { err(lineno,"pop cs e invalido"); return; }
            if (pop_seg[a.reg][1]) emit8(pop_seg[a.reg][0]), emit8(pop_seg[a.reg][1]);
            else emit8(pop_seg[a.reg][0]);
        } else { err(lineno,"pop exige registrador de 32 bits, segmento ou memoria"); }
        return;
    }

    // ---- int imm8
    if (str_eq(m,"int")) {
        Operand a; parse_operand(ln->op1, &a, lineno);
        if (fasm_error) return;
        uint32_t v;
        if (a.kind!=OP_IMM) { err(lineno,"int exige imediato"); return; }
        if (!op_value(&a, lineno, pass2, &v)) return;
        if (v > 255) { err(lineno,"int: numero > 255"); return; }
        emit8(0xCD);
        emit8((uint8_t)v);
        return;
    }

    err(lineno, "Instrucao desconhecida");
}

// ----------------------------------------------------------------
// Leitura de uma linha do fonte (erro se passar do limite)
// ----------------------------------------------------------------
static int read_line(const char *src, int *pi, char *buf, int lineno) {
    int i=*pi, li=0;
    while (src[i] && src[i]!='\n') {
        if (li<FASM_MAX_LINE-1) buf[li++]=src[i];
        else err_at(lineno,FASM_MAX_LINE-1,"Linha longa demais");
        i++;
    }
    buf[li]=0;
    if (src[i]=='\n') i++;
    *pi=i;
    return !fasm_error;
}

// Entra num rótulo: rótulo global muda o escopo dos locais.
// pass=1 define; pass=2 só confere se o endereço bate com a passagem 1.
static int enter_label(const Line *ln, int lineno, int pass) {
    char full[FASM_NAME];
    ctx_col = ln->lcol; ev_base_col = 0;
    if (ln->label[0]=='.') {
        if (!resolve_name(ln->label, full, lineno)) return 0;
    } else {
        copy_str(cur_global, ln->label, 32);
        copy_str(full, ln->label, FASM_NAME);
    }
    if (pass==1) {
        sym_define(full, out_pos, 0, 0, lineno);
    } else {
        int idx = sym_find(full);
        if (idx>=0 && syms[idx].offset != out_pos) err(lineno,"Tamanho inconsistente entre passagens");
    }
    return !fasm_error;
}

// Passagem 0: equ puro (valor final) ou adiado (valor provisório 0).
static void pass0_equ(const Line *ln, int lineno, int *n_deferred) {
    ctx_col = ln->mcol; ev_base_col = ln->acol;
    if (!ln->label[0])         { err(lineno,"equ exige um nome"); return; }
    if (ln->label[0]=='.')     { err_at(lineno,ln->lcol,"equ nao pode ser rotulo local"); return; }
    Val v;
    probe_mode = 1; probe_failed = 0;
    int ok = eval_all(ln->args, lineno, 0, &v);
    probe_mode = 0;
    if (ok && !probe_failed) {
        sym_define(ln->label, v.n, 1, 1, lineno);
    } else {
        (*n_deferred)++;
        sym_define(ln->label, 0, 1, 0, lineno);
    }
}

// Passagem 1: valor de um equ adiado (usa rótulos/$ conhecidos agora).
static void pass1_equ(const Line *ln, int lineno) {
    int idx = sym_find(ln->label);
    if (idx<0 || syms[idx].pure) return;
    ctx_col = ln->acol; ev_base_col = ln->acol;
    Val v; uint32_t r;
    if (!eval_all(ln->args, lineno, 1, &v)) return;
    if (!val_resolve(&v, lineno, 0, 1, &r)) return;
    sym_define(ln->label, r, 1, 0, lineno);
}

// ----------------------------------------------------------------
// Listagem (.lst): endereço, bytes e fonte de cada linha + símbolos
// ----------------------------------------------------------------
#define FASM_MAX_LST   4096          // linhas de fonte na listagem

static uint16_t lst_off[FASM_MAX_LST+1];   // offset do início de cada linha (passagem 2)
static int      lst_want;                  // pedir listagem
static char    *lst_buf;                   // resultado (kmalloc) — quem usa libera
static uint32_t lst_len;

typedef struct { char *buf; uint32_t len; uint32_t cap; } Lw;   // buf=0: só conta

static void lw_ch(Lw *w, char c) {
    if (w->buf && w->len < w->cap) w->buf[w->len] = c;
    w->len++;
}
static void lw_str(Lw *w, const char *s) { while (*s) lw_ch(w, *s++); }
static void lw_sp(Lw *w, int n) { while (n-- > 0) lw_ch(w, ' '); }
static void lw_hex(Lw *w, uint32_t v, int digits) {
    for (int k=digits-1; k>=0; k--) lw_ch(w, "0123456789ABCDEF"[(v >> (4*k)) & 0xF]);
}
static void lw_dec(Lw *w, uint32_t v, int width) {
    char t[12]; int n = 0;
    if (v == 0) t[n++] = '0';
    while (v > 0) { t[n++] = (char)('0' + v % 10); v /= 10; }
    lw_sp(w, width - n);
    while (n > 0) lw_ch(w, t[--n]);
}

// até 6 bytes em hex, preenchendo com espaços até 12 colunas
static void lw_bytes(Lw *w, uint32_t from, uint32_t n) {
    uint32_t k = 0;
    for (; k < n && k < 6; k++) lw_hex(w, out_buf[from + k], 2);
    lw_sp(w, (int)(6 - k) * 2);
}

static void build_listing(Lw *w, const char *src) {
    lw_str(w, "; fasm - listagem (enderecos absolutos; carga em 0x");
    lw_hex(w, load_base, 8);
    lw_str(w, ")\n");

    int i = 0, ln = 1, last_file = -1;
    while (src[i] && ln <= FASM_MAX_LST) {
        int s = i;
        while (src[i] && src[i]!='\n') i++;
        int e = i;
        if (src[i]=='\n') i++;
        while (e > s && src[e-1]=='\r') e--;

        uint32_t a = lst_off[ln-1], n = (uint32_t)lst_off[ln] - a;
        int lf, lo;
        map_line(ln, &lf, &lo);
        if (pp_nfiles > 1 && lf != last_file) {            // marca troca de arquivo
            lw_str(w, "; --- ");
            lw_str(w, lf > 0 ? pp_fname[lf] : "fonte principal");
            lw_str(w, " ---\n");
        }
        last_file = lf;
        lw_dec(w, (uint32_t)lo, 4); lw_ch(w, ' ');
        if (n > 0) { lw_hex(w, load_base + a, 8); lw_ch(w, ' '); lw_bytes(w, a, n); }
        else       lw_sp(w, 9 + 12);
        lw_sp(w, 2);
        for (int k=s; k<e && k-s<46; k++) lw_ch(w, src[k]=='\t' ? ' ' : src[k]);
        lw_ch(w, '\n');

        uint32_t done = n > 6 ? 6 : n;
        int rows = 1;
        while (done < n && rows < 3) {
            uint32_t chunk = n - done > 6 ? 6 : n - done;
            lw_sp(w, 5); lw_hex(w, load_base + a + done, 8); lw_ch(w, ' ');
            lw_bytes(w, a + done, chunk);
            lw_ch(w, '\n');
            done += chunk; rows++;
        }
        if (done < n) {
            lw_sp(w, 14); lw_str(w, "... +"); lw_dec(w, n - done, 0); lw_str(w, " bytes\n");
        }
        ln++;
    }
    if (src[i]) lw_str(w, "; ... listagem truncada (muitas linhas)\n");

    lw_str(w, "\n; simbolos\n");
    for (int k=0; k<nsyms; k++) {
        if (!syms[k].defined) continue;
        int n = 0;
        while (syms[k].name[n]) { lw_ch(w, syms[k].name[n]); n++; }
        lw_sp(w, n < 20 ? 20 - n : 1);
        if (syms[k].is_const) { lw_str(w, "= "); lw_hex(w, syms[k].offset, 8); }
        else                  { lw_str(w, "  "); lw_hex(w, load_base + syms[k].offset, 8); }
        lw_ch(w, '\n');
    }
}

static void make_listing(const char *src) {
    Lw w = { 0, 0, 0 };
    build_listing(&w, src);                       // 1a vez: só mede
    char *b = (char*)kmalloc(w.len + 1);
    if (!b) return;
    Lw w2 = { b, 0, w.len };
    build_listing(&w2, src);
    b[w2.len] = 0;
    lst_buf = b; lst_len = w2.len;
}

static void lst_free(void) {
    if (lst_buf) { kfree(lst_buf); lst_buf = 0; lst_len = 0; }
}

// ----------------------------------------------------------------
// Relatório de erros no terminal
// ----------------------------------------------------------------
static void put_num(int v, int width) {
    char t[12]; int n = 0;
    if (v <= 0) t[n++] = '0';
    while (v > 0) { t[n++] = (char)('0' + v % 10); v /= 10; }
    for (int k=n; k<width; k++) terminal_putchar(' ');
    while (n > 0) terminal_putchar(t[--n]);
}

#define FASM_SHOW_COLS  70           // largura máxima do fonte mostrado

static void fasm_report_errors(void) {
    for (int k=0; k<fasm_nerrs; k++) {
        ErrRec *r = &errs[k];
        if (r->oline > 0) {
            if (r->file > 0) {
                terminal_writestring("Erro em ");
                terminal_writestring(pp_fname[r->file]);
                terminal_writestring(", linha ");
            } else {
                terminal_writestring("Erro na linha ");
            }
            put_num(r->oline, 0);
            terminal_writestring(": ");
        } else {
            terminal_writestring("Erro: ");
        }
        terminal_writestring(r->msg);
        terminal_putchar('\n');
        if (r->oline > 0 && r->src[0]) {
            put_num(r->oline, 5);
            terminal_writestring(" | ");
            for (int i=0; r->src[i] && i<FASM_SHOW_COLS; i++) terminal_putchar(r->src[i]);
            terminal_putchar('\n');
            if (r->col >= 1 && r->col <= FASM_SHOW_COLS) {
                terminal_writestring("      | ");
                for (int i=1; i<r->col; i++) terminal_putchar(' ');
                terminal_writestring("^\n");
            }
        }
    }
    if (fasm_toomany) {
        terminal_writestring("(ha mais erros; corrija estes primeiro)\n");
    } else if (fasm_nerrs > 1) {
        put_num(fasm_nerrs, 0);
        terminal_writestring(" erros.\n");
    }
}

// ----------------------------------------------------------------
// Monta o texto fonte completo
// ----------------------------------------------------------------
// Fim de linha: o erro da linha já foi registrado; zera para a próxima.
// Retorna 1 se deve parar de vez (muitos erros).
static int end_line(void) {
    fasm_error = 0;
    return fasm_toomany;
}

static void assemble_source(const char *src0) {
    nsyms=0; out_pos=0;
    fasm_error=0; fasm_errmsg[0]=0; fasm_errline=0;
    fasm_nerrs=0; fasm_any=0; fasm_toomany=0; ctx_col=0; ev_base_col=0; g_ln=0;
    probe_mode=0; probe_failed=0; cur_iter=-1; changed=0; adaptive=0;
    unresolved=0; unres_line=0; line_pos=0; pos_ok=0; cur_global[0]=0;
    ev_strict=0; divzero=0; load_base=FASM_LOAD_BASE;
    lst_buf=0; lst_len=0;
    for (unsigned k=0; k<sizeof site_bits; k++) site_bits[k]=0;
    g_src = 0;

    const char *src = "";
    char linebuf[FASM_MAX_LINE];
    Line ln;
    int lineno, i, n_deferred = 0;
    uint32_t size1 = 0;
    int nlines = 0;

    // ---- Pré-processador: %include, %define, macros, incbin ----
    if (!pp_run(src0)) goto finish;
    src = pp_out.buf ? pp_out.buf : "";
    g_src = src;

    // ---- Passagem 0: constantes equ ----
    lineno=1; i=0;
    while (src[i]) {
        read_line(src, &i, linebuf, lineno);
        parse_line(linebuf, &ln, lineno, 0);
        if (!fasm_error && str_eq(ln.mnem,"equ")) pass0_equ(&ln, lineno, &n_deferred);
        if (end_line()) goto finish;
        lineno++;
    }

    // ---- Passagem 1: rótulos, tamanhos e equ adiados (itera até estabilizar) ----
    pos_ok = 1;
    for (int iter=0; iter<FASM_MAX_ITER; iter++) {
        cur_iter = iter; changed = 0; unresolved = 0; unres_line = 0; divzero = 0;
        adaptive = (n_deferred > 0);
        out_pos=0; lineno=1; i=0; cur_global[0]=0;
        while (src[i]) {
            read_line(src, &i, linebuf, lineno);
            parse_line(linebuf, &ln, lineno, 0);
            line_pos = out_pos;
            if (!fasm_error) {
                if (ln.label[0] && !str_eq(ln.mnem,"equ")) enter_label(&ln, lineno, 1);
                if (!fasm_error) {
                    if (str_eq(ln.mnem,"equ"))  pass1_equ(&ln, lineno);
                    else if (ln.mnem[0])        assemble_line(&ln, lineno, 0);
                }
            }
            if (end_line()) goto finish;
            lineno++;
        }
        if (fasm_any) break;                  // já há erros: não adianta iterar
        if (!adaptive) break;                 // nada depende de iteração
        if (iter>0 && !changed) break;        // estabilizou
        if (iter==FASM_MAX_ITER-1) {
            err(0,"Nao convergiu (equ/times/saltos circulares?)");
            end_line();
        }
    }
    if (!fasm_any && divzero) {
        err_at(divzero_line, divzero_col, "Divisao por zero");
        end_line();
    }
    if (!fasm_any && unresolved) {
        err(unres_line,"Simbolo indefinido em expressao");
        end_line();
    }
    if (fasm_any) goto finish;
    size1 = out_pos;

    // ---- Passagem 2: emissão ----
    ev_strict = 1;
    out_pos=0; lineno=1; i=0; cur_global[0]=0;
    while (src[i]) {
        if (lineno <= FASM_MAX_LST+1) lst_off[lineno-1] = (uint16_t)(out_pos > 0xFFFF ? 0xFFFF : out_pos);
        read_line(src, &i, linebuf, lineno);
        parse_line(linebuf, &ln, lineno, 0);
        line_pos = out_pos;
        if (!fasm_error) {
            if (ln.label[0] && !str_eq(ln.mnem,"equ")) enter_label(&ln, lineno, 2);
            if (!fasm_error && ln.mnem[0]) assemble_line(&ln, lineno, 1);
        }
        if (end_line()) goto finish;
        lineno++;
    }
    nlines = lineno - 1;
    if (nlines <= FASM_MAX_LST) lst_off[nlines] = (uint16_t)(out_pos > 0xFFFF ? 0xFFFF : out_pos);
    if (!fasm_any && out_pos != size1) { err(0,"Tamanho inconsistente entre passagens"); end_line(); }

finish:
    fasm_error = fasm_any;
    if (!fasm_any && lst_want && out_pos <= FASM_MAX_OUT) make_listing(src);
    g_src = 0; g_ln = 0;
    pp_free();
}

// ----------------------------------------------------------------
// API pública
// ----------------------------------------------------------------
// remove 'n' caracteres do começo (e os espaços seguintes)
static void fasm_strip_front(char *b, int n) {
    int k = n; while (b[k]==' ') k++;
    int j = 0; while (b[k]) b[j++] = b[k++];
    b[j] = 0;
}

void fasm_assemble(const char *arg, char drive) {
    while (*arg==' ') arg++;
    if (!*arg) { terminal_writestring("Uso: fasm <arquivo.asm> [-l] [-O0]\n"); return; }

    (void)drive;

    // opcoes (no fim ou no comeco da linha): -l gera <nome>.lst, -O0 so formas longas
    char abuf[128]; int an = 0, want_lst = 0, no_opt = 0;
    while (arg[an] && an < 127) { abuf[an] = arg[an]; an++; }
    while (an > 0 && abuf[an-1]==' ') an--;
    abuf[an] = 0;
    for (;;) {
        if (an >= 2 && abuf[an-2]=='-' && abuf[an-1]=='l' && (an==2 || abuf[an-3]==' ')) {
            want_lst = 1; an -= 2;
        } else if (an >= 3 && abuf[an-3]=='-' && (abuf[an-2]=='O'||abuf[an-2]=='o') &&
                   abuf[an-1]=='0' && (an==3 || abuf[an-4]==' ')) {
            no_opt = 1; an -= 3;
        } else if (an >= 2 && abuf[0]=='-' && abuf[1]=='l' && (abuf[2]==' ' || abuf[2]==0)) {
            want_lst = 1; fasm_strip_front(abuf, 2); an = 0; while (abuf[an]) an++;
            continue;
        } else if (an >= 3 && abuf[0]=='-' && (abuf[1]=='O'||abuf[1]=='o') && abuf[2]=='0' &&
                   (abuf[3]==' ' || abuf[3]==0)) {
            no_opt = 1; fasm_strip_front(abuf, 3); an = 0; while (abuf[an]) an++;
            continue;
        } else break;
        while (an > 0 && abuf[an-1]==' ') an--;
        abuf[an] = 0;
    }
    if (!abuf[0]) { terminal_writestring("Uso: fasm <arquivo.asm> [-l] [-O0]\n"); return; }

    char spath[128], opath[128], lpath[128];
    if (vfs_default_ext(abuf, "asm", spath, sizeof spath) < 0) { terminal_writestring("Nome invalido.\n"); return; }
    vfs_change_ext(spath, "bin", opath, sizeof opath);
    vfs_change_ext(spath, "lst", lpath, sizeof lpath);

    const uint8_t *sdata; uint32_t ssize; void *srel;
    int lrc = vfs_load(spath, &sdata, &ssize, &srel);
    if (lrc < 0) {
        terminal_writestring("Arquivo fonte: "); terminal_writestring(vfs_strerror(lrc)); terminal_putchar('\n');
        return;
    }

    lst_want = want_lst;
    opt_on = !no_opt;
    assemble_source((const char *)sdata);       // o texto sempre termina em '\0'
    vfs_release(srel);

    if (fasm_error) { fasm_report_errors(); return; }

    if (out_pos > FASM_MAX_OUT) { lst_free(); terminal_writestring("Programa grande demais.\n"); return; }

    int wrc = vfs_save(opath, out_buf, out_pos);
    if (wrc < 0) {
        lst_free();
        terminal_writestring("Nao consegui gravar o .bin: "); terminal_writestring(vfs_strerror(wrc)); terminal_putchar('\n');
        return;
    }

    terminal_writestring("Montado: ");
    terminal_writestring(opath);
    terminal_writestring(" (");
    char nb[8]; int ni=0; uint32_t v=out_pos;
    if (v==0) nb[ni++]='0';
    while (v>0) { nb[ni++]=(char)('0'+v%10); v/=10; }
    for (int k=ni-1;k>=0;k--) terminal_putchar(nb[k]);
    terminal_writestring(" bytes)\n");

    if (want_lst) {
        if (!lst_buf) {
            terminal_writestring("Sem memoria para a listagem.\n");
        } else {
            int lwrc = vfs_save(lpath, (const uint8_t *)lst_buf, lst_len);
            if (lwrc < 0) {
                terminal_writestring("Nao consegui gravar o .lst: "); terminal_writestring(vfs_strerror(lwrc)); terminal_putchar('\n');
            } else {
                terminal_writestring("Listagem: "); terminal_writestring(lpath); terminal_putchar('\n');
            }
            lst_free();
        }
    }
}
