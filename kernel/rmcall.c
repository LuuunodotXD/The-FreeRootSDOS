// rmcall.c -- ver rmcall.h
//
// A thunk fica no .text do kernel (entre rm_thunk_start e rm_thunk_end) e e COPIADA pra
// RM_BASE antes de cada chamada. Todos os enderecos dentro dela sao calculados como
// (rotulo - rm_thunk_start + RM_BASE), entao ela roda em qualquer lugar onde for copiada.
//
// Passo a passo (cada etapa e um "salto longo" porque muda o tipo do segmento de codigo):
//   32 bits (kernel) -> 16 bits protegido (segmentos de 64K) -> modo real -> INT 10h
//   -> 16 bits protegido -> 32 bits (kernel) -> restaura GDT, IDT, CR0 e a pilha
#include "rmcall.h"
#include <stdint.h>
#include "io.h"

#define RM_BASE   0x1000
#define RM_STACK  0x0F00       // pilha de 16 bits, cresce pra baixo a partir daqui (0x500-0xF00 livre)

#define A(sym) "((" #sym " - rm_thunk_start) + 0x1000)"

__asm__(
    ".text\n"
    ".globl rm_thunk_start\n"
    ".globl rm_thunk_end\n"
    ".globl rm_thunk_args\n"
    ".balign 16\n"
    "rm_thunk_start:\n"
    ".code32\n"
    // ---------------- entrada em 32 bits (chamada como funcao C normal) ----------------
    "    pushfl\n"
    "    pushal\n"
    "    cli\n"
    "    movl %esp, " A(t_saved_esp) "\n"
    "    sgdt " A(t_saved_gdtr) "\n"
    "    sidt " A(t_saved_idtr) "\n"
    "    movl %cr0, %eax\n"
    "    movl %eax, " A(t_saved_cr0) "\n"
    "    lgdt " A(t_gdtr) "\n"
    "    ljmp $0x18, $" A(t_pm16) "\n"
    // ---------------- 16 bits protegido ----------------
    ".code16\n"
    "t_pm16:\n"
    "    movw $0x20, %ax\n"
    "    movw %ax, %ds\n"
    "    movw %ax, %es\n"
    "    movw %ax, %fs\n"
    "    movw %ax, %gs\n"
    "    movw %ax, %ss\n"
    "    movl $0x0F00, %esp\n"
    "    movl %cr0, %eax\n"
    "    andl $0x7FFFFFFE, %eax\n"          // tira PE (modo real) e PG
    "    movl %eax, %cr0\n"
    "    ljmp $0, $" A(t_rm) "\n"
    // ---------------- modo real ----------------
    "t_rm:\n"
    "    xorw %ax, %ax\n"
    "    movw %ax, %ds\n"
    "    movw %ax, %es\n"
    "    movw %ax, %fs\n"
    "    movw %ax, %gs\n"
    "    movw %ax, %ss\n"
    "    movw $0x0F00, %sp\n"
    "    lidt " A(t_rm_idt) "\n"
    "    movw " A(rm_thunk_args) "+0, %ax\n"
    "    movw " A(rm_thunk_args) "+2, %bx\n"
    "    movw " A(rm_thunk_args) "+4, %cx\n"
    "    sti\n"                            // a BIOS de video as vezes espera o tick do timer
    "    int $0x10\n"
    "    cli\n"
    "    cld\n"
    "    movw %ax, " A(rm_thunk_args) "+6\n"
    // ---------------- volta ----------------
    "    lgdtl " A(t_gdtr) "\n"
    "    movl " A(t_saved_cr0) ", %eax\n"
    "    movl %eax, %cr0\n"
    "    ljmpl $0x08, $" A(t_back32) "\n"
    ".code32\n"
    "t_back32:\n"
    "    movw $0x10, %ax\n"
    "    movw %ax, %ds\n"
    "    movw %ax, %es\n"
    "    movw %ax, %fs\n"
    "    movw %ax, %gs\n"
    "    movw %ax, %ss\n"
    "    movl " A(t_saved_esp) ", %esp\n"
    "    lgdt " A(t_saved_gdtr) "\n"
    "    lidt " A(t_saved_idtr) "\n"
    "    popal\n"
    "    popfl\n"
    "    ret\n"
    // ---------------- dados ----------------
    ".balign 8\n"
    "t_gdt:\n"
    "    .quad 0\n"
    "    .quad 0x00CF9A000000FFFF\n"        // 0x08: codigo 32 bits plano
    "    .quad 0x00CF92000000FFFF\n"        // 0x10: dados 32 bits plano
    "    .quad 0x00009A000000FFFF\n"        // 0x18: codigo 16 bits, limite 64K
    "    .quad 0x000092000000FFFF\n"        // 0x20: dados 16 bits, limite 64K
    "t_gdtr:\n"
    "    .word 39\n"
    "    .long " A(t_gdt) "\n"
    "t_rm_idt:\n"
    "    .word 0x3FF\n"
    "    .long 0\n"
    "t_saved_gdtr: .word 0\n .long 0\n"
    "t_saved_idtr: .word 0\n .long 0\n"
    "t_saved_cr0:  .long 0\n"
    "t_saved_esp:  .long 0\n"
    "rm_thunk_args:\n"
    "    .word 0, 0, 0, 0\n"                // AX, BX, CX, AX de retorno
    "rm_thunk_end:\n"
    ".code32\n"
);

extern uint8_t rm_thunk_start[], rm_thunk_end[], rm_thunk_args[];

static int rm_on = 1;

void rm_enable(int on) { rm_on = on; }
int  rm_enabled(void)  { return rm_on; }

// A BIOS espera o PIC no mapa antigo (IRQ0-7 -> 0x08, IRQ8-15 -> 0x70) e o timer a ~18 Hz.
// O kernel usa outro mapa (0x20/0x28) e 1000 Hz, entao trocamos durante a chamada e
// devolvemos tudo depois. Sem isso, qualquer interrupcao dentro da BIOS cai em lugar errado.
static void pic_set(uint8_t b1, uint8_t b2, uint8_t m1, uint8_t m2) {
    outb(0x20, 0x11); io_wait();  outb(0xA0, 0x11); io_wait();
    outb(0x21, b1);   io_wait();  outb(0xA1, b2);   io_wait();
    outb(0x21, 0x04); io_wait();  outb(0xA1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait();  outb(0xA1, 0x01); io_wait();
    outb(0x21, m1);               outb(0xA1, m2);
}

static void pit_set(uint16_t div) {
    outb(0x43, 0x36); outb(0x40, (uint8_t)(div & 0xFF)); outb(0x40, (uint8_t)(div >> 8));
}

int rm_int10(uint16_t ax, uint16_t bx, uint16_t cx) {
    if (!rm_on) return -1;

    // copia a thunk pra baixo de 1 MiB
    volatile uint8_t *dst = (volatile uint8_t *)RM_BASE;
    for (uint32_t i = 0; i < (uint32_t)(rm_thunk_end - rm_thunk_start); i++) dst[i] = rm_thunk_start[i];

    volatile uint16_t *args = (volatile uint16_t *)(RM_BASE + (rm_thunk_args - rm_thunk_start));
    args[0] = ax; args[1] = bx; args[2] = cx; args[3] = 0;

    uint8_t m1 = inb(0x21), m2 = inb(0xA1);
    uint32_t fl;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(fl) : : "memory");
    pic_set(0x08, 0x70, 0xFE, 0xFF);        // so o timer ligado
    pit_set(0);                             // 65536 = ~18,2 Hz, como a BIOS espera

    void (*entry)(void) = (void (*)(void))RM_BASE;
    entry();

    pit_set(1193182u / 1000u);              // volta pra 1 ms por tick
    pic_set(0x20, 0x28, m1, m2);
    // devolve as interrupcoes como estavam antes (a thunk salvou o flag ja com IF=0)
    if (fl & 0x200) __asm__ volatile("sti" : : : "memory");
    return args[3];
}
