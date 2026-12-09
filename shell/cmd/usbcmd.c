// usbcmd.c -- comando "usb": diagnostico do USB (principalmente pra PC real, que nao tem log)
#include "usbcmd.h"
#include "usb.h"
#include "terminal.h"
#include <stdint.h>

static void put(const char *s) { terminal_writestring(s); }

static void put_uint(uint32_t v) {
    char t[11]; int n = 0;
    if (v == 0) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) terminal_putchar(t[--n]);
}

static void put_hex2(uint8_t v) {
    const char *h = "0123456789ABCDEF";
    terminal_putchar(h[v >> 4]);
    terminal_putchar(h[v & 0xF]);
}

static void pad(int n) { while (n-- > 0) terminal_putchar(' '); }

// o comando e "usb" sozinho (ignora maiusculas e espacos no fim)
static int is_usb(const char *c) {
    while (*c == ' ') c++;
    if ((c[0] | 0x20) != 'u' || (c[1] | 0x20) != 's' || (c[2] | 0x20) != 'b') return 0;
    c += 3;
    while (*c == ' ') c++;
    return *c == 0;
}

int usb_shell_command(const char *cmd) {
    if (!is_usb(cmd)) return 0;

    // ---- controladores achados no PCI ----
    int ns = usb_seen_count();
    put("Controladores USB (PCI): "); put_uint((uint32_t)ns); put("\n");
    if (ns == 0) put("  nenhum controlador USB encontrado\n");
    for (int i = 0; i < ns; i++) {
        uint8_t bus, slot, func, pi; int started;
        usb_seen_info(i, &bus, &slot, &func, &pi, &started);
        put("  "); put_hex2(bus); put(":"); put_hex2(slot); put("."); put_uint(func); put("  ");
        const char *n = pi == 0x00 ? "UHCI" : pi == 0x10 ? "OHCI" : pi == 0x20 ? "EHCI" : pi == 0x30 ? "xHCI" : "?";
        put(n); pad(6 - 4);
        if (pi == 0x30)      put("sem driver\n");
        else if (started)    put("iniciado\n");
        else                 put("NAO iniciou\n");
    }

    // ---- dispositivos ----
    put("Dispositivos enumerados: "); put_uint((uint32_t)usb_dev_count()); put("\n");
    UsbDevInfo d;
    for (int i = 0; usb_dev_info(i, &d); i++) {
        put("  end "); put_uint(d.addr); pad(d.addr < 10 ? 2 : 1);
        const char *sp = d.speed == USB_LOW ? "baixa" : d.speed == USB_FULL ? "total" : "alta ";
        put(sp); put("  "); put(d.hcd);
        if (d.parent_addr) { put("  hub "); put_uint(d.parent_addr); put(" porta "); }
        else               { put("  porta "); }
        put_uint(d.port);
        put("  ");
        if (d.is_hub)         put("hub");
        else if (d.kind == 1) { put("teclado  pacotes: "); put_uint(d.pkts); }
        else if (d.kind == 2) { put("mouse  pacotes: "); put_uint(d.pkts); }
        else                  put("sem driver");
        put("\n");
    }

    // ---- ultimas falhas anotadas ----
    int nl = usb_log_count();
    if (nl) {
        put("Avisos:\n");
        for (int i = 0; i < nl; i++) {
            int v;
            const char *m = usb_log_get(i, &v);
            put("  "); put(m);
            if (v) { put(" "); put_uint((uint32_t)v); }
            put("\n");
        }
    }
    return 1;
}
