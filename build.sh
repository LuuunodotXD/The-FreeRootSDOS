#!/bin/bash
# ============================================================
# FreeRootSDOS - Script de build (x86 / amd64 nativo)
# Use este script em máquinas x86 ou amd64.
# Para outras arquiteturas (ARM, RISC-V, etc.) use crossb.sh.
# ============================================================
set -e

# ------------------------------------------------------------
# Verifica ferramentas necessárias
# ------------------------------------------------------------
check_tool() {
    if ! command -v "$1" &>/dev/null; then
        echo "ERRO: '$1' não encontrado. Instale com:"
        echo "  $2"
        exit 1
    fi
}

check_tool gcc     "sudo apt install build-essential"
check_tool nasm    "sudo apt install nasm"
check_tool ld      "sudo apt install binutils"
check_tool objcopy "sudo apt install binutils"
check_tool dd      "sudo apt install coreutils"

# Verifica se o gcc gera código de 32 bits e se o ld linka elf_i386. O kernel é
# freestanding (sem libc), então não depende do gcc-multilib completo: o teste usa
# as mesmas flags do build, em vez de linkar com a libc como o teste antigo fazia.
check_32bit() {
    local tmp
    tmp=$(mktemp -d) || { echo "ERRO: não consegui criar pasta temporária."; exit 1; }
    printf '#include <stdint.h>\nuint32_t f(uint32_t a) { return a * 3 + 1; }\nvoid _start(void) { f(1); }\n' > "$tmp/t.c"

    if ! gcc -m32 -march=i386 -ffreestanding -fno-pie -fno-stack-protector \
             -c "$tmp/t.c" -o "$tmp/t.o" 2>"$tmp/err"; then
        echo "ERRO: o gcc não gera código de 32 bits (-m32). Instale com:"
        echo "  sudo apt install gcc-multilib"
        sed 's/^/  gcc: /' "$tmp/err" | head -5
        rm -rf "$tmp"; exit 1
    fi
    if ! ld -m elf_i386 -nostdlib -e _start "$tmp/t.o" -o "$tmp/t.elf" 2>"$tmp/err"; then
        echo "ERRO: o ld não linka elf_i386. Instale/atualize o binutils:"
        echo "  sudo apt install binutils"
        sed 's/^/  ld: /' "$tmp/err" | head -5
        rm -rf "$tmp"; exit 1
    fi
    rm -rf "$tmp"
}
check_32bit

# Escreve um número em little-endian com 'n' bytes (só printf, sem python)
read_bytes() {                           # lê bytes <valor> <quantos bytes>
    local v=$1 n=$2 i
    for ((i = 0; i < n; i++)); do
        # shellcheck disable=SC2059  # o formato do printf e montado de proposito (escape octal de cada byte)
        printf "\\$(printf '%03o' $(( (v >> (8 * i)) & 255 )))"
    done
}

# Superblock: "FROS" + versão(2) + kernel LBA/setores(4+4) + fs LBA/setores(4+4), resto zerado até 512
gen_superblock() {                    # gera superblock <arquivo de saída>
    {
        printf 'FROS'
        read_bytes 1 2                   # versão
        read_bytes "$KERNEL_LBA" 4
        read_bytes "$KERNEL_SECS" 4
        read_bytes "$FS_LBA" 4
        read_bytes "$FS_SECS" 4
    } > "$1"
    local used
    used=$(wc -c < "$1")
    dd if=/dev/zero bs=1 count=$((512 - used)) >> "$1" 2>/dev/null
}

# ------------------------------------------------------------
# Layout do disco (precisa bater com boot/superblock.inc)
# ------------------------------------------------------------
STAGE2_LBA=1
STAGE2_SECS=15
SB_LBA=16
KERNEL_LBA=17
KERNEL_SECS=863
FS_LBA=$((KERNEL_LBA + KERNEL_SECS))   # 880
FS_SECS=2000
DISK_SECS=2880                          # tamanho total da imagem (1,44 MB, sem folga)

# Pastas do build:
#   build/       resultado final (boot.bin, loader.bin, superblock.bin, kernel.bin, kernel.elf)
#   build/src/   copia plana dos fontes (apagada no fim, se tudo deu certo)
#   build/obj/   objetos (.o) e intermediarios; ficam pra conferir tamanho (size/objdump)
BUILD="build"
SRC="$BUILD/src"
OBJ="$BUILD/obj"

# ------------------------------------------------------------
# 1. Prepara diretório de build (flat — todos os fontes juntos)
# ------------------------------------------------------------
echo "==> Preparando $BUILD/ (src/ obj/)"
rm -rf "$BUILD"
mkdir -p "$SRC" "$OBJ"

# Todas as pastas de fontes, achadas sozinhas (nao precisa listar nada ao mexer na arvore).
# Fora: build/ (saida), .git e pastas ocultas. Os nomes de arquivo sao unicos, entao a copia plana e segura.
SRC_DIRS=$(find . -type d ! -path "./build" ! -path "./build/*" ! -path "*/.*" | sort)

echo "==> Copiando fontes para $SRC/"
for d in $SRC_DIRS; do
    if [ -d "$d" ]; then
        cp "$d"/*.c   "$SRC/" 2>/dev/null || true
        cp "$d"/*.h   "$SRC/" 2>/dev/null || true
        cp "$d"/*.asm "$SRC/" 2>/dev/null || true
        cp "$d"/*.inc "$SRC/" 2>/dev/null || true
        cp "$d"/*.ld  "$SRC/" 2>/dev/null || true
    fi
done

# a partir daqui estamos em build/src/; "../" e o resultado final e "../obj/" os objetos
cd "$SRC"

# ------------------------------------------------------------
# 2. Bootloader Stage 1 (512 bytes, vai no setor 0)
# ------------------------------------------------------------
echo "==> Montando Stage 1 (boot.asm)"
nasm -f bin boot.asm -o ../boot.bin

SIZE1=$(wc -c < ../boot.bin)
if [ "$SIZE1" -ne 512 ]; then
    echo "ERRO: boot.bin tem $SIZE1 bytes, deveria ter exatamente 512."
    exit 1
fi

# ------------------------------------------------------------
# 3. Bootloader Stage 2 (loader.asm)
# ------------------------------------------------------------
echo "==> Montando Stage 2 (loader.asm)"
nasm -f bin loader.asm -o ../obj/loader_raw.bin

SIZE2=$(wc -c < ../obj/loader_raw.bin)
MAXSIZE2=$((STAGE2_SECS * 512))
if [ "$SIZE2" -gt "$MAXSIZE2" ]; then
    echo "ERRO: loader.bin tem $SIZE2 bytes, mas o limite é $MAXSIZE2 ($STAGE2_SECS setores)."
    echo "Aumente STAGE2_SECS neste script e em boot/superblock.inc."
    exit 1
fi

dd if=/dev/zero bs=512 count=$STAGE2_SECS of=../loader.bin 2>/dev/null
dd if=../obj/loader_raw.bin   of=../loader.bin bs=512 seek=0 conv=notrunc 2>/dev/null

# ------------------------------------------------------------
# 4. Entry point do kernel (entry.asm)
# ------------------------------------------------------------
echo "==> Montando entry point (entry.asm)"
nasm -f elf32 entry.asm -o ../obj/entry.o

# ------------------------------------------------------------
# 5. Compila todo o código C do kernel com gcc nativo (-m32)
# ------------------------------------------------------------
echo "==> Compilando kernel (C) com gcc nativo"
# -O2 pro dia a dia. Pra depurar com gdb, troque por -Og; se faltar espaco, troque por -Os.
CFLAGS="-m32 -march=i386 -mtune=i386 -ffreestanding -nostdlib -fno-pie -fno-pic \
 -fno-stack-protector -fno-strict-aliasing -fno-tree-loop-distribute-patterns \
 -fno-asynchronous-unwind-tables -fno-unwind-tables -mpreferred-stack-boundary=2 \
 -O2 -I."

for src in *.c; do
    obj="../obj/${src%.c}.o"
    echo "  CC $src"
    # shellcheck disable=SC2086  # CFLAGS são intencionalmente expandidas para passar múltiplas flags
    gcc $CFLAGS -c "$src" -o "$obj"
done

# ------------------------------------------------------------
# 6. Linka tudo com ld nativo (-m elf_i386)
# ------------------------------------------------------------
echo "==> Linkando kernel.elf"
# array: aguenta nomes com espaco ou comecando com "-", sem ls|grep e sem aviso do shellcheck
# O linker.ld cita "entry.o(.text)" pelo nome, entao o ld roda de dentro de obj/ (sem caminho)
cd ../obj
OBJS=()
for o in ./*.o; do
    [ "$o" = "./entry.o" ] && continue      # o entry.o vai primeiro na linha do ld
    OBJS+=("$o")
done
ld -m elf_i386 -T ../src/linker.ld -o ../kernel.elf entry.o "${OBJS[@]}"
cd ../src

# ------------------------------------------------------------
# 7. Extrai binário plano do kernel
# ------------------------------------------------------------
echo "==> Gerando kernel.bin"
objcopy -O binary ../kernel.elf ../kernel.bin

KSIZE=$(wc -c < ../kernel.bin)
MAXKSIZE=$((KERNEL_SECS * 512))
if [ "$KSIZE" -gt "$MAXKSIZE" ]; then
    echo "ERRO: kernel.bin tem $KSIZE bytes, mas o limite é $MAXKSIZE ($KERNEL_SECS setores)."
    echo "Aumente KERNEL_SECS neste script (e ajuste FS_LBA de acordo)."
    exit 1
fi

# ------------------------------------------------------------
# 8. Gera o superblock (512 bytes com os LBAs do disco)
# ------------------------------------------------------------
echo "==> Gerando superblock"
gen_superblock ../superblock.bin

# ------------------------------------------------------------
# 8.5. Valida que tudo cabe no tamanho de disco escolhido
# ------------------------------------------------------------
TOTAL_NEEDED=$((FS_LBA + FS_SECS))
if [ "$TOTAL_NEEDED" -gt "$DISK_SECS" ]; then
    echo "ERRO: layout precisa de $TOTAL_NEEDED setores, mas DISK_SECS=$DISK_SECS."
    echo "Aumente DISK_SECS, ou reduza KERNEL_SECS/FS_SECS."
    exit 1
fi

# ------------------------------------------------------------
# 9. Monta a imagem de disco final
# ------------------------------------------------------------
cd ../..
echo "==> Montando imagem de disco (os_image.img)"

dd if=/dev/zero            of=os_image.img bs=512 count=$DISK_SECS 2>/dev/null

dd if="$BUILD/boot.bin"       of=os_image.img bs=512 seek=0           conv=notrunc 2>/dev/null
dd if="$BUILD/loader.bin"     of=os_image.img bs=512 seek=$STAGE2_LBA conv=notrunc 2>/dev/null
dd if="$BUILD/superblock.bin" of=os_image.img bs=512 seek=$SB_LBA     conv=notrunc 2>/dev/null
dd if="$BUILD/kernel.bin"     of=os_image.img bs=512 seek=$KERNEL_LBA conv=notrunc 2>/dev/null

# Os fontes copiados ja cumpriram o papel (os originais seguem nas pastas do projeto)
rm -rf "$SRC"

# ------------------------------------------------------------
# 10. Resumo
# ------------------------------------------------------------
echo ""
echo "==> Build concluído"
echo ""
echo "Layout do disco:"
printf "  %-10s LBA %-6s %s setores\n" "Stage1"   "0"            "1"
printf "  %-10s LBA %-6s %s setores\n" "Stage2"   "$STAGE2_LBA"  "$STAGE2_SECS"
printf "  %-10s LBA %-6s %s setores\n" "SuperBlk" "$SB_LBA"      "1"
printf "  %-10s LBA %-6s %s setores\n" "Kernel"   "$KERNEL_LBA"  "$KERNEL_SECS"
printf "  %-10s LBA %-6s %s setores\n" "FS"       "$FS_LBA"      "$FS_SECS"
echo ""
echo "Tamanhos:"
ls -lh "$BUILD/kernel.bin" os_image.img
echo ""
echo "Para rodar:"
echo "  qemu-system-i386 -drive format=raw,file=os_image.img,if=ide \\"
echo "    -netdev user,id=net0 -device rtl8139,netdev=net0"
