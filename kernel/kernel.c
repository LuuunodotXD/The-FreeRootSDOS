#include "idt.h"
#include "kmalloc.h"
#include "fs.h"
#include "fs_disk.h"
#include "vfs.h"
#include "env.h"
#include "tty.h"
#include "input.h"
#include "terminal.h"
#include "shell.h"
#include "sound.h"
#include "netdev.h"
#include "storage.h"
#include "video.h"
#include "framebuffer.h"  // ← VBE framebuffer (prioridade 1)
#include "vga_mode.h"     // ← VGA12H (prioridade 2, fallback)
#include "vbe.h"
#include "sb16.h"
#include "adlib.h"
#include "beep.h"
#include "rtl8139.h"
#include "e1000.h"
#include "pcnet.h"
#include "ne2000.h"
#include "disk.h"
#include "floppy.h"
#include "memdisk.h"
#include "net.h"
#include "icmp.h"

void kernel_main(uint32_t fs_lba, uint32_t boot_drive) {
    // O aviso do memdisk fica na memoria baixa (0x7E40): le antes de qualquer outra coisa.
    int live = memdisk_detect();

    idt_init();
    kmalloc_init();

    if (live) {
        memdisk_register();         // boot por CD/memdisk: o disco do sistema e a imagem na RAM
    } else if (boot_drive < 0x80) {
        floppy_register();
    } else {
        disk_register();
    }
    storage_init();

    fs_init();
    fsd_init_at(fs_lba);
    vfs_init();                 // unidades A: C: H: (depois do fs e do fsd)
    env_init();
    tty_init();
    input_init();               // USB: teclado e mouse (o PS/2 ja subiu no idt_init)

    // Vídeo: Framebuffer VBE → VGA 12h (fallback)
    // fb_register() checa VbeInfo em 0x7E00; falha silenciosamente se VBE
    // não foi configurado pelo loader (hardware sem suporte VBE).
    fb_register();
    video_register(&vga12h_drv);
    video_init();

    // Som: SB16 → AdLib → PC Beeper
    sb16_register();
    adlib_register();
    pc_beep_register();
    sound_init();

    // Rede: RTL8139 → E1000 → PCnet → NE2000
    rtl8139_register();
    e1000_register();
    pcnet_register();
    ne2000_register();
    netdev_init();

    net_init();
    icmp_init();
    terminal_initialize();

    terminal_writestring("FreeRootSDOS v0.8 Pulsar\n");
    // terminal_writestring("Video: ");
    // terminal_writestring(video_driver_name());
    // terminal_putchar('\n');
    terminal_writestring("Som:   ");
    terminal_writestring(sound_driver_name());
    terminal_putchar('\n');
    terminal_writestring("Rede:  ");
    terminal_writestring(netdev_present() ? netdev_driver_name() : "sem placa");
    terminal_putchar('\n');
    if (memdisk_present())
        terminal_writestring("Modo live: o sistema esta na RAM, nada do que voce gravar sera salvo.\n");
    terminal_writestring("Digite 'balloon' para iniciar a interface grafica.\n\n");

    shell_run();
}
