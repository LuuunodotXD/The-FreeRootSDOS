# FreeRootSDOS™

Sistema operacional minimalista escrito em C e Assembly x86, com bootloader próprio em dois estágios, kernel em modo protegido 32-bit, sistemas de arquivos próprios e FAT12, USB, interface gráfica Balloon e pilha de rede completa (TCP/IP, DHCP, DNS, HTTP e HTTPS com TLS 1.2).

> **Versão atual: 0.8 "Pulsar"**

![Balloon rodando em PC real](https://i.imgur.com/xGgeWIg.jpeg)

Roda a partir de um 386, foi pensado para caber em cerca de 4 MiB de RAM e já foi testado em QEMU, 86Box e em PC real (placa H61, BIOS AMI, sem porta PS/2, saída HDMI, boot por Ventoy).

**Também disponível em ISO (CD):** a imagem pronta para gravar ou usar em máquina virtual fica na página de [Releases](../../releases). O projeto que gera a ISO (isolinux + memdisk) tem repositório separado: **ISO-For-FreeRootSDOS** — <REPOSITORY_URL>.

---

## Estrutura do projeto

```
FreeRootSDOS/
├── boot/                 # Bootloader: Stage 1 e 2, disco, A20, GDT, superblock, entrada do kernel
├── kernel/               # Kernel, IDT/IRQ, kmalloc, E/S, rmcall (BIOS), ACPI/poweroff, VBE
├── lib/
│   └── compress/         # deflate e inflate (usados por gzip, zip e tar.gz)
├── fs/
│   ├── vfs/              # Camada VFS (unidades, caminhos, cache)
│   ├── frfs/             # FRFS: sistema de arquivos próprio (C: e H:)
│   └── fat/              # FAT12 (disquete A:/B:)
├── net/
│   ├── stack/            # ARP, IP, ICMP, UDP, TCP
│   ├── app/              # DHCP, DNS, cliente HTTP/HTTPS
│   └── tls/              # TLS 1.2, SHA-256, AES-GCM, P-256 (crypto, p256, tls)
├── shell/
│   ├── shell.c env.c programs.c
│   ├── term/             # Terminal de texto e terminais virtuais (terminal, tty)
│   ├── cmd/              # Comandos: arquivos, texto, rede, pipes, variáveis, tty, usb
│   ├── archive/          # gzip, tar e zip
│   └── tools/            # fasm (assembler), midiplay e scripts (.cha)
├── gui/
│   ├── balloon.c         # Interface gráfica Balloon
│   ├── runsilent.c       # Roda comandos do shell em silêncio para o Balloon
│   ├── lib/              # gfx, ui, fonte da interface e visualizador BMP
│   └── apps/             # Navegador, Campo Minado, Snake, operações de arquivos
├── drivers/
│   ├── bus/              # PCI e ISA
│   ├── input/            # Camada de entrada + ps2/ (teclado e mouse)
│   ├── usb/              # hcd/ (UHCI, OHCI, EHCI), hubs e HID (teclado/mouse)
│   ├── sound/            # adlib/, sb16/ e pc_beep/ (SB16, AdLib OPL2, PC Speaker)
│   ├── net/              # rtl8139/, e1000/, pcnet/ e ne2000/
│   ├── storage/          # ata/, floppy/, memdisk/ e camada de armazenamento
│   └── video/            # vga/ (modo 12h, texto, fontes), framebuffer/ e camada de vídeo
├── build/                # Gerado pelo build: binários finais (obj/ temporário)
├── crossb.sh             # Build com cross-compiler i686 (outras arquiteturas)
├── build.sh              # Build nativo x86 / amd64 (gcc -m32)
└── README.md
```

---

## Funcionalidades

### Bootloader (v2.0)

Na v0.7 o Stage 2 só carregava o kernel. Na v2.0 virou um pequeno ambiente de boot:

- **Stage 1** (512 bytes, setor 0): lê o Stage 2 pelo mesmo módulo de disco do Stage 2
- **Leitura de disco** (`disk.asm`): LBA estendido (INT 13h/42h) com fallback para **CHS** (INT 13h/02h, geometria pela INT 13h/08h). É o que permite **bootar por disquete** (a v0.7 só bootava de disco IDE) e rodar em 386/486; descobre a geometria real da mídia (1,44 MB em drive de 2,88 MB)
- **Stage 2** (`loader.asm`): painel de boot (disco, modo de leitura, memória, kernel), contagem regressiva e **mini-shell** (`boot`, `help`, `info`, `ver`, `cls`, `mem`, `reboot`)
- **A20** com verificação: porta 0x92, depois controlador de teclado
- GDT flat 32-bit, entrada em modo protegido e carga do kernel com barra de progresso
- **Mapa de memória E820** (com INT 15h/88h como alternativa) entregue ao kernel em 0x6000
- **VBE**: tenta 1024×768, 800×600 e 640×480 em 32 bpp e guarda o resultado para o kernel
- **Erros de disco** explicados em português (código da BIOS + dica)
- **Superblock** (setor 16) com versão e as regiões do disco (Stage 2, kernel, sistema de arquivos)
- Funciona em 386/486 reais, em PCs modernos com BIOS legado e por Ventoy (memdisk)

![Painel de boot e mini-shell](https://i.imgur.com/fA2TQno.png)

### Núcleo

- Kernel em C com terminal VGA (16 cores, scroll, cursor de hardware) e vários terminais virtuais
- IDT/IRQ completa: 32 exceções da CPU, timer PIT a 1000 Hz, teclado e mouse
- Kernel panic com dump de registradores
- Heap próprio (`kmalloc`) com blocos de 64 KB
- **Desligamento por ACPI** (S5, lendo RSDP/RSDT/FACP/DSDT) com alternativas para QEMU, Bochs e VirtualBox
- O comando `info` mostra a quantidade de RAM que o kernel ocupa, memória, CPU e dispositivos detectados
- O comando `vol` mostra as unidades de armazenamento, incluindo disco do sistema, heap e disquetes

![Comando info e vol no shell de texto](https://i.imgur.com/395bB4r.png)

### Vídeo

- Modo texto VGA 80x25 e modo gráfico 12h (640×480, 16 cores, planar)
- **Troca de modo pelo BIOS**: o kernel volta ao modo real por um thunk (INT 10h), configurando PIC e PIT para o BIOS e restaurando tudo depois. Funciona em placas que ignoram a programação direta dos registradores VGA (testado em saída HDMI)
- Se o BIOS não responder, cai na programação direta dos registradores
- Volta ao modo texto sem reiniciar

### Entrada

- Teclado e mouse **PS/2**, com detecção de ausência do controlador (PCs sem porta PS/2 iniciam rápido)
- Teclado e mouse **USB** (HID), inclusive atrás de hubs
- LED de Caps Lock no teclado USB
- Camada de entrada única: os dois tipos funcionam juntos

### USB

![Saída do comando usb](https://i.imgur.com/6u6YGyG.png)

- Controladores **UHCI, OHCI e EHCI**, enumeração de dispositivos e hubs
- Classe HID: teclado (protocolo de boot) e mouse
- Comando `usb` com diagnóstico: controladores, portas, dispositivos e avisos sobre o que não é suportado

### Armazenamento e sistema de arquivos

- **VFS** com unidades:

| Unidade | Descrição |
|---|---|
| `A:` | Disquete FAT12 (boot, troca de disco automática, formatação rápida) |
| `B:` | Segundo disquete, se o PC tiver |
| `C:` | Disco do sistema, FRFS, persistente (ATA/IDE). Na ISO (memdisk) vira outra letra para o `H:` |
| `H:` | Memória RAM, volátil |

- **Disquetes** (novo na 0.8): boot por disquete, FAT12 completo em `A:` e `B:`, troca de disco detectada sozinha, `format A:` rápido, e cópia entre disquete, disco e RAM

![Disquete no Explorador do Balloon](https://i.imgur.com/SOiOo7w.png)

- **FRFS**: sistema próprio, diretórios, nomes 8.3, sem diferenciar maiúsculas
- Caminhos com barra normal: `A:/docs/a.txt`, `C:leia.txt`, `/raiz.txt`
- Cada unidade lembra a própria pasta atual
- Suporte a memdisk (imagem carregada por Ventoy ou pela ISO): o loader detecta o memdisk sozinho e, nesse caso, o disquete de boot não vira disco do sistema. `A:` e `B:` ficam livres para disquetes reais e `C:` aponta para o heap (`H:`), sem persistência
- Copiar e mover entre unidades, com curingas (`*` e `?`) e pastas

### Som — HAL com detecção automática

O primeiro driver detectado é o único ativo, evitando conflito de portas (OPL em 0x388):

| Prioridade | Driver | Hardware |
|---|---|---|
| 1 | **Sound Blaster 16** | OPL3 FM, DSP 4.xx |
| 2 | **AdLib OPL2** | OPL2 FM |
| 3 | **PC Speaker** | PIT canal 2 (sempre presente) |

Também há o reprodutor de arquivos **MIDI** (`midi`), que mapeia os instrumentos GM para os timbres do chip FM.

![Navegador abrindo uma página HTTPS](https://i.imgur.com/H5MYLzP.png)

### Rede — HAL com detecção automática

Primeiro driver detectado via PCI/ISA vira o ativo:

| Prioridade | Driver | Detecção |
|---|---|---|
| 1 | **RTL8139** | PCI 10EC:8139 |
| 2 | **E1000** | PCI 8086:100E / 100F, MMIO |
| 3 | **PCnet-PCI II** | PCI 1022:2000 |
| 4 | **NE2000** | ISA/PCI legado |

Pilha de protocolos:

- **ARP, IP, ICMP, UDP, TCP**
- **DHCP** (configuração automática) e **DNS**
- Cliente **HTTP** com redirects e `chunked`, gravando direto no disco (sem limite fixo de tamanho)
- **HTTPS com TLS 1.2**: cifras ECDHE-RSA e ECDHE-ECDSA com AES-128-GCM, curva P-256, SHA-256 (tudo implementado do zero, sem bibliotecas)
- Hora pela rede (`ntp`)

### Compactação e arquivos

- **gzip / gunzip / zcat** (deflate com níveis 1 a 9)
- **tar** (criar, listar, extrair, com `.tgz`)
- **zip / unzip** (criar, listar, extrair)
- Soma de verificação: `crc32`, `md5sum`, `sha256sum`

### Interface gráfica Balloon

![Área de trabalho do Balloon com a dock](https://i.imgur.com/N9ue055.png)

- Ambiente gráfico estilo Macintosh/Windows 95, modo 12h (640×480, 16 cores), com **visual totalmente refeito na 0.8**: ícones novos, relevo (bevel) em botões e janelas, barras novas e nova paleta
- Todas as cores vêm de um tema único, então os temas trocam o visual inteiro sem reiniciar
- Janelas arrastáveis, redimensionáveis, minimizáveis e maximizáveis, com Alt+Tab
- **Dock** na parte de baixo com os programas, indicador de janela aberta (traço cheio) ou minimizada (tracejado) e dica com o nome ao parar o mouse. Clicar de novo no programa em foco minimiza; clicar de novo restaura
- Repintura parcial: o que muda é repintado, não a tela toda (barra de menus, ícones da dock, menus, janelas e jogos)
- Menu de contexto (botão direito) com opções dinâmicas
- Menu Balloon com **Sobre**, **Aparência**, **Voltar ao Shell**, **Reiniciar** e **Desligar**
- Relógio 12h na barra de menus
- Ícones no desktop (arrastáveis, atalhos para arquivos e programas)
- Janelas novas abrem longe da dock, sem ficar por baixo dela
- Mouse e teclado PS/2 ou USB

**Aparência**: temas prontos (Clássico, Grafite, Floresta, Vinho, Noite, Contraste), cores soltas da interface, papéis de parede (cor lisa, Oceano, Pôr do sol, Floresta, Noite, Pontilhado, Grade), prévia e botão Aplicar. A escolha é salva.

![Painel Aparência com temas e papéis de parede](https://i.imgur.com/lO6602t.png)

**Programas na dock**: Terminal, Arquivos, Rede, Navegador, Campo Minado, Editor, Sobre, Snake, Aparência.

- **Terminal gráfico**: histórico (↑/↓), Home/End, Insert/Delete, Ctrl+←/→, Tab para completar comandos e nomes de arquivo
- **Explorador de arquivos**: unidades e caminho, lista com rolagem, copiar, recortar, colar, renomear, excluir, criar pasta e arquivo, extrair arquivos compactados
- **Navegador**: HTML em fluxo (a página aparece enquanto baixa), http e https, links relativos, redirects, barra de endereço editável, botões voltar/avançar/ir, títulos, negrito, links, listas, citações, tabelas simples e `<pre>`; ESC cancela
- **Editor de texto**: barra de status (arquivo, linha:coluna), Ctrl+S salva, Ctrl+Q fecha, pergunta se quer salvar
- **Rede**: janela com o estado da conexão
![Editor de texto](https://i.imgur.com/6TvlB3q.png)

- **Campo Minado**: quatro níveis (Mini, Iniciante, Intermediário e Especialista), bandeiras, teclado, timer que anda sozinho, botão reiniciar; repinta só as células que mudam
- **Snake**: modos com paredes ou atravessando, três velocidades, recorde por modo; repinta só o que mudou

![Campo Minado e Snake](https://i.imgur.com/KkKLMSm.png)

- **Sobre**: versão, resolução e recursos

### Shell

- Histórico, edição de linha, autocompletar com Tab (comandos e arquivos)
- Comandos separados por `;`, **pipes** (`|`) e **redirecionamento** (`>` e `>>`)
- **Variáveis**: locais, globais (`export`), `$NOME`, `${NOME:-padrão}`, `${#NOME}`, embutidas `$PWD $DRIVE $TTY $TTYNAME`; as globais ficam em `C:/.VAR/ENV.VAR`
- **Scripts** `.cha` e binários `.bin` (carregados em 0x20000)
- **Perfil**: `C:/.VAR/PROFILE.CHA` e `TTYn.CHA` rodam ao abrir o terminal
- **Terminais virtuais** (Alt+F1–F8), com nome e comando de início por terminal
![Terminais virtuais e variáveis](https://i.imgur.com/ywCVJsh.png)

- **fasm**: assembler x86-32 próprio (sintaxe Intel, modo protegido flat) que gera `.bin`
  - quase todo o conjunto do 386: aritmética, lógicas, deslocamentos, `movzx/movsx`, `bt*`, `bsf/bsr`, `setCC`, `cmovCC`, strings com `rep`, `in/out`, registradores de controle, `lgdt/lidt`, `cpuid`, `rdtsc`, `rdmsr`...
  - prefixos `lock` e de segmento (`[fs:eax]`), `cmpxchg` e `xadd`
  - diretivas `db dw dd resb equ times align org incbin`, rótulos locais e expressões
  - pré-processador: `%include`, `%define`, `%ifdef`, `%macro`
  - otimização de tamanho automática (saltos curtos, imediatos de 8 bits)
- Utilitários de texto: `more`, `grep`, `head`, `tail`, `wc`, `sort`, `uniq`, `cmp`, `diff`, `find`, `du`, `echo`, `touch`

---

## Compilar e rodar

### Requisitos

```
nasm
gcc + gcc-multilib      (para build.sh: x86/amd64 nativo)
i686-linux-gnu-gcc      (para crossb.sh: outras arquiteturas)
i686-linux-gnu-ld
qemu-system-i386
```

### Build

Em x86 ou amd64 (recomendado):
```bash
chmod +x build.sh
./build.sh
```

Em ARM, RISC-V ou qualquer outra arquitetura (requer cross-compiler):
```bash
chmod +x crossb.sh
./crossb.sh
```

Os scripts procuram as fontes pelas pastas (sem lista fixa de arquivos), compilam em `build/obj/` e deixam em `build/` só o resultado final. A imagem `os_image.img` fica na raiz. O código é compilado com `-O2`.

### Rodar no QEMU

Configuração mínima:
```bash
qemu-system-i386 -drive format=raw,file=os_image.img,if=ide \
  -device adlib \
  -netdev user,id=net0 -device e1000,netdev=net0
```

Com Sound Blaster 16:
```bash
qemu-system-i386 -drive format=raw,file=os_image.img,if=ide \
  -device sb16 \
  -netdev user,id=net0 -device e1000,netdev=net0
```

Com RTL8139:
```bash
qemu-system-i386 -drive format=raw,file=os_image.img,if=ide \
  -device sb16 \
  -netdev user,id=net0 -device rtl8139,netdev=net0
```

Com teclado e mouse USB:
```bash
qemu-system-i386 -drive format=raw,file=os_image.img,if=ide \
  -usb -device usb-ehci -device usb-kbd -device usb-mouse
```

Sem parâmetros de rede (o OS detecta o que o QEMU emular):
```bash
qemu-system-i386 -drive format=raw,file=os_image.img,if=ide
```

Teste de compatibilidade com hardware legado:
```bash
qemu-system-i386 -cpu 486 -drive format=raw,file=os_image.img,if=ide
```

### Rodar pela ISO (CD)

Baixe `freerootsdos.iso` na página de [Releases](https://github.com/LuuunodotXD/The-FreeRootSDOS/releases) (ou gere a sua com o projeto **ISO-For-FreeRootSDOS**, que usa ISOLINUX 4.07 + MEMDISK e a imagem `os_image.img` deste projeto). A mesma imagem serve para disquete, HD e CD, sem flag de build.

```bash
qemu-system-i386 -cdrom freerootsdos.iso -boot d \
  -netdev user,id=net0 -device rtl8139,netdev=net0
```

Para testar `A:`/`B:` com disquetes reais ou imagens, acrescente `-fda disco.img` (e `-fdb outro.img`).

Como a imagem roda na RAM (MEMDISK), nada é gravado: `C:` é o `H:` e tudo some ao reiniciar. A ISO também é híbrida, então pode ser gravada em pendrive.

**Projeto da ISO (ISO-For-FreeRootSDOS):** <https://github.com/LuuunodotXD/ISO-For-FreeRootSDOS>

### Rodar em PC real

Grave a imagem em um pendrive ou disco com `dd`, ou use o Ventoy (a imagem é carregada via memdisk). Precisa de BIOS legado ou módulo de compatibilidade (CSM).

---

## Comandos

A ajuda tem 6 páginas: `help`, `help 2` ... `help 6`.

### Sistema

| Comando | Descrição |
|---|---|
| `help [2-6]` | ajuda (páginas 1 a 6) |
| `balloon` | abre a interface gráfica |
| `info` | informações do sistema |
| `clear` | limpa a tela |
| `reboot` / `poweroff` | reinicia ou desliga (ACPI) |
| `date` / `uptime` | data/hora e tempo de boot |
| `sleep <ms>` | pausa em milissegundos |
| `time` / `drive` | hora e unidade no prompt |
| `color` / `bgcolor <0-F>` | cor do texto e do fundo |
| `log <texto>` / `log:<X> <texto>` | imprime mensagem (opcionalmente na cor X) |
| `meminfo` | uso do heap e do disco |
| `usb` | diagnóstico USB |
| `beep` | toca uma nota |
| `midi <arq.mid>` | reproduz música MIDI |
| `exit` | fecha este terminal |

### Arquivos e unidades

| Comando | Descrição |
|---|---|
| `a:` `c:` `h:` | troca de unidade |
| `drives` / `vol [X:]` | lista unidades e espaço livre |
| `dir [-a][-s] [pasta]` | lista (a = ocultos, s = árvore) |
| `md` / `rmdir <pasta>...` | cria / remove pastas |
| `pwd` / `cd <pasta>` | caminho atual / navega (`A:/x`, `..`, `/`) |
| `write <arq> [texto]` | cria ou edita arquivo |
| `cat` / `type <arq>` | mostra o conteúdo |
| `append <arq> <texto>` | adiciona linha ao arquivo |
| `copy` / `move [-vqn] <orig>... <dest>` | copia ou move (aceita `*`, `?` e pastas) |
| `del [-vqf] <alvo>...` | remove arquivos e pastas |
| `rename <old> <new>` | renomeia |
| `format [X:]` | formata a unidade |
| `touch <arq>...` | cria arquivo vazio / atualiza |

### Programas

| Comando | Descrição |
|---|---|
| `edit <arq>` | editor de texto (Ctrl+S salva, Ctrl+Q sai) |
| `hexdump <arq>` | editor hexadecimal |
| `calc <expr>` | calculadora (+ - * / % ^, parênteses, hex 0x) |
| `fasm <arq.asm>` | monta e gera `.bin` |
| `view <img.bmp>` | visualizador BMP (320×200, 216 cores); qualquer tecla volta ao shell (consertado na 0.8) |

### Texto, pipes e verificação

| Comando | Descrição |
|---|---|
| `cmd \| cmd` | pipe |
| `cmd > arq` / `cmd >> arq` | grava / acrescenta a saída |
| `more [-n N] [arq]` | mostra página por página |
| `grep [-invclr] padrão [arq...]` | procura texto (`. * ^ $`) |
| `head` / `tail [-n N] [arq]` | primeiras / últimas linhas |
| `wc [-lwc] [arq...]` | conta linhas, palavras e bytes |
| `sort [-rnuf]` / `uniq [-cd]` | ordena / remove repetidas |
| `cmp a b` / `diff a b` | compara arquivos |
| `find [pasta] [-name p] [-type f\|d]` | procura arquivos |
| `du [pasta]` | espaço usado |
| `crc32` / `md5sum` / `sha256sum <arq...>` | somas de verificação |
| `echo [-n] texto` | imprime texto |

### Rede e compactação

| Comando | Descrição |
|---|---|
| `wget <url>` | baixa por HTTP/HTTPS e grava no disco |
| `ping <host\|ip>` | ICMP echo (4 pacotes) |
| `resolve <host>` | consulta DNS |
| `arping <ip>` / `arp` | resolução ARP / tabela ARP |
| `ifconfig` | configuração de rede e driver ativo |
| `ntp` | acerta a hora pela rede |
| `tcptest` | teste TCP |
| `gzip [-1..-9] <f>` / `gunzip <f.gz>` / `zcat <f.gz>` | compacta / descompacta / mostra |
| `tar c\|t\|x <arq>` | cria, lista ou extrai `.tar` e `.tgz` |
| `zip <arq.zip> ...` / `unzip [-l] <arq.zip> [pasta]` | cria / extrai `.zip` |

### Variáveis e terminais

| Comando | Descrição |
|---|---|
| `NOME=valor` / `set [-g] NOME=v` | variável local / global |
| `export NOME[=v]` | variável global |
| `unset [-g] NOME...` | apaga (aceita `*` e `?`) |
| `env [-g\|-l\|-a] [padrão]` | lista; `env save`, `load`, `clear` |
| `tty [list]` | mostra os terminais |
| `tty new [N]` / `switch N` / `kill N` | abre, troca e fecha terminais |
| `tty name [N] nome` / `run N cmd` / `save` | nome, comando de início e gravação |

---

## Histórico de versões

O texto completo de cada versão está em [CHANGELOG.md](CHANGELOG.md).

| Versão | Destaques |
|---|---|
| **0.8 "Pulsar"** | Balloon com dock, temas e papéis de parede, explorador, navegador e jogos; USB (UHCI/OHCI/EHCI, hubs, teclado e mouse); HTTPS com TLS 1.2; DHCP; FAT12 e VFS com unidades A:/B:/C:/H:; gzip, tar e zip; pipes, redirecionamento, variáveis e terminais virtuais; assembler `fasm`; vídeo pelo BIOS (funciona em PC real via HDMI); desligamento ACPI; bootloader 2.0 |
| 0.7 "Tsar" | Bootloader reescrito (dois estágios, LBA, A20, GDT), reestruturação de pastas, HAL de som (SB16 + AdLib + PC Beeper), HAL de rede (RTL8139 + E1000 + PCnet + NE2000), `build.sh` nativo x86/amd64, `ifconfig` agnóstico de driver |
| 0.6 "Reforged" | Bootloader mínimo, tudo na raiz, RTL8139 fixo, AdLib fixo |

---

## Licença

Licença BSD 2-Clause — livre para uso, modificação e distribuição comercial com créditos ao autor.

Feito por **LuuunoXD**
