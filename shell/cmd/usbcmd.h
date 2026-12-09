#ifndef USBCMD_H
#define USBCMD_H

// Comando "usb" do shell: mostra os controladores USB achados, os dispositivos enumerados
// e os ultimos motivos de falha. No seu shell, chame (junto dos outros comandos):
//     if (usb_shell_command(cmd)) return 1;
// Retorna 1 se o comando era "usb" (e ja foi executado), 0 se nao e com a gente.
int usb_shell_command(const char *cmd);

#endif
