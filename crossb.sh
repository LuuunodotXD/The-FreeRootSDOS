#!/bin/bash
# ============================================================
# FreeRootSDOS - Script de build
# ============================================================
set -e

# ------------------------------------------------------------
# Toolchain cross: usa o primeiro que existir, nesta ordem
#   1. i686-linux-gnu-<ferramenta>   (no PATH)
#   2. i686-linux-<ferramenta>       (no PATH)
#   3. /opt/i686-linux-gnu/bin/i686-linux-<ferramenta>
# ------------------------------------------------------------
find_tools() {                    # acha ferramenta gcc/ld ->  caminho completo
    local c
    for c in "i686-linux-gnu-$1" "i686-linux-$1" "/opt/i686-linux-gnu/bin/i686-linux-$1"; do
        if command -v "$c" >/dev/null 2>&1; then
            command -v "$c"
            return 0
        fi
    done
    return 1
}

CC=$(find_tools gcc) || {
    echo "ERRO: não foi possível encontrar o gcc cross (i686-linux-gnu-gcc, i686-linux-gcc ou /opt/i686-linux-gnu/bin/i686-linux-gcc)."
    exit 1
}
LD=$(find_tools ld) || {
    echo "ERRO: não foi possível encontrar o ld cross (i686-linux-gnu-ld, i686-linux-ld ou /opt/i686-linux-gnu/bin/i686-linux-ld)."
    exit 1
}
echo "==> gcc: $CC"
echo "==> ld:  $LD"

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
DISK_SECS=2880                          # tamanho total da imagem (1,44MB, sem folga)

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
# 3. Bootloader Stage 2 (loader.asm — mini-shell)
# ------------------------------------------------------------
echo "==> Montando Stage 2 (loader.asm)"
nasm -f bin loader.asm -o ../obj/loader_raw.bin

SIZE2=$(wc -c < ../obj/loader_raw.bin)
MAXSIZE2=$((STAGE2_SECS * 512))
if [ "$SIZE2" -gt "$MAXSIZE2" ]; then
    echo "ERRO: loader.bin tem $SIZE2 bytes, mas o limite e $MAXSIZE2 ($STAGE2_SECS setores)."
    echo "Aumente STAGE2_SECS neste script e em boot/superblock.inc."
    exit 1
fi

# Preenche com zeros até completar STAGE2_SECS setores exatos
dd if=/dev/zero bs=512 count=$STAGE2_SECS of=../loader.bin 2>/dev/null
dd if=../obj/loader_raw.bin of=../loader.bin bs=512 seek=0 conv=notrunc 2>/dev/null

# ------------------------------------------------------------
# 4. Entry point do kernel (entry.asm)
# ------------------------------------------------------------
echo "==> Montando entry point (entry.asm)"
nasm -f elf32 entry.asm -o ../obj/entry.o

# ------------------------------------------------------------
# 5. Compila todo o código C do kernel
# ------------------------------------------------------------
echo "==> Compilando kernel (C)"
CFLAGS="-m32 -march=i386 -mtune=i386 -ffreestanding -nostdlib -fno-pie -fno-pic \
 -fno-stack-protector -fno-strict-aliasing -fno-tree-loop-distribute-patterns \
 -fno-asynchronous-unwind-tables -fno-unwind-tables -mpreferred-stack-boundary=2 \
 -O2 -I."

for src in *.c; do
    obj="../obj/${src%.c}.o"
    echo "  CC $src"
    # shellcheck disable=SC2086  # CFLAGS são intencionalmente expandidas para passar múltiplas flags
    "$CC" $CFLAGS -c "$src" -o "$obj"
done

# ------------------------------------------------------------
# 6. Linka tudo (entry.o sempre primeiro — garante _start em 0x10000)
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
"$LD" -m elf_i386 -T ../src/linker.ld -o ../kernel.elf entry.o "${OBJS[@]}"
cd ../src

# ------------------------------------------------------------
# 7. Extrai binário plano do kernel
# ------------------------------------------------------------
echo "==> Gerando kernel.bin"
objcopy -O binary ../kernel.elf ../kernel.bin

KSIZE=$(wc -c < ../kernel.bin)
MAXKSIZE=$((KERNEL_SECS * 512))
if [ "$KSIZE" -gt "$MAXKSIZE" ]; then
    echo "ERRO: kernel.bin tem $KSIZE bytes, mas o limite e $MAXKSIZE ($KERNEL_SECS setores)."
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

dd if=/dev/zero of=os_image.img bs=512 count=$DISK_SECS 2>/dev/null

dd if="$BUILD/boot.bin"       of=os_image.img bs=512 seek=0            conv=notrunc 2>/dev/null
dd if="$BUILD/loader.bin"     of=os_image.img bs=512 seek=$STAGE2_LBA  conv=notrunc 2>/dev/null
dd if="$BUILD/superblock.bin" of=os_image.img bs=512 seek=$SB_LBA      conv=notrunc 2>/dev/null
dd if="$BUILD/kernel.bin"     of=os_image.img bs=512 seek=$KERNEL_LBA  conv=notrunc 2>/dev/null

# Os fontes copiados ja cumpriram o papel (os originais seguem nas pastas do projeto)
rm -rf "$SRC"

# ------------------------------------------------------------
# 10. Resumo
# ------------------------------------------------------------
echo ""
echo "==> Build concluido"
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
