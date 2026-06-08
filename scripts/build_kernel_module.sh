#!/bin/bash
# scripts/build_kernel_module.sh
# Compila so2_location.ko para RISC-V.
#
# vermagic esperado: "6.15.5 SMP preempt_rt mod_unload riscv"
#
# Workaround: o kernel Makefile rejeita caminhos com espaços (KERNEL_DIR e M=).
# Solução: kernel source em /tmp/linux-6.15.5, módulo compilado em /tmp/so2_kmod.
set -e

CURDIR="${1:-$(pwd)}"
MODULE_DIR="$CURDIR/kernel"
MODULE_KO="$MODULE_DIR/so2_location.ko"
KERNEL_VER="6.15.5"
KERNEL_DIR="/tmp/linux-${KERNEL_VER}"
KERNEL_TAR="$CURDIR/arquivos-qemu/linux-${KERNEL_VER}.tar.xz"
BUILD_TMPDIR="/tmp/so2_kmod"
EXPECTED_VERMAGIC="6.15.5 SMP preempt_rt mod_unload riscv"

# ── 0. Já existe com vermagic correto? ────────────────────────────────────────
if [ -f "$MODULE_KO" ]; then
    ACTUAL=$(strings "$MODULE_KO" | grep "^vermagic=" | sed 's/^vermagic=//')
    if [ "$ACTUAL" = "$EXPECTED_VERMAGIC" ]; then
        echo "✓ so2_location.ko já existe com vermagic correto"
        exit 0
    else
        echo "  AVISO: vermagic incorreto: '$ACTUAL'"
        echo "  Esperado:                  '$EXPECTED_VERMAGIC'"
        echo "  Recompilando..."
        rm -f "$MODULE_KO"
    fi
fi

echo ">>> Compilando so2_location.ko (kernel $KERNEL_VER)..."

# ── 1. Dependências do host ───────────────────────────────────────────────────
MISSING=""
for pkg in bison flex libssl-dev libelf-dev bc; do
    dpkg -l "$pkg" 2>/dev/null | grep -q "^ii" || MISSING="$MISSING $pkg"
done
if [ -n "$MISSING" ]; then
    echo "  Instalando:$MISSING"
    sudo apt-get install -y $MISSING
fi

# ── 2. Host GCC (Ubuntu 24.04 pode não ter bare 'gcc', só gcc-13/gcc-14) ─────
export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:$PATH"
HOSTCC=""
for ver in "" "-14" "-13" "-12" "-11"; do
    command -v "gcc${ver}" &>/dev/null && HOSTCC="gcc${ver}" && break
done
if [ -z "$HOSTCC" ]; then
    echo "ERRO: nenhum gcc encontrado. Instale com: sudo apt-get install gcc"
    exit 1
fi
echo "  Host compiler:  $($HOSTCC --version | head -1)"

# ── 3. Cross-compiler RISC-V ─────────────────────────────────────────────────
CC_RISCV=""
for ver in 14 13 12; do
    command -v "riscv64-linux-gnu-gcc-${ver}" &>/dev/null && CC_RISCV="riscv64-linux-gnu-gcc-${ver}" && break
done
[ -z "$CC_RISCV" ] && command -v riscv64-linux-gnu-gcc &>/dev/null && CC_RISCV="riscv64-linux-gnu-gcc"
if [ -z "$CC_RISCV" ]; then
    echo "  Instalando gcc-riscv64-linux-gnu..."
    sudo apt-get install -y gcc-riscv64-linux-gnu
    CC_RISCV="riscv64-linux-gnu-gcc"
fi
echo "  Cross-compiler: $($CC_RISCV --version | head -1)"

# ── 4. Kernel source (extraído para /tmp — sem espaços no caminho) ────────────
if [ ! -d "$KERNEL_DIR" ]; then
    mkdir -p "$CURDIR/arquivos-qemu"
    if [ ! -f "$KERNEL_TAR" ]; then
        echo "  Baixando linux-${KERNEL_VER}.tar.xz (~140MB)..."
        wget --show-progress \
            "https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-${KERNEL_VER}.tar.xz" \
            -O "${KERNEL_TAR}.tmp" \
        || wget --show-progress \
            "https://mirrors.edge.kernel.org/pub/linux/kernel/v6.x/linux-${KERNEL_VER}.tar.xz" \
            -O "${KERNEL_TAR}.tmp"

        SIZE=$(stat -c%s "${KERNEL_TAR}.tmp" 2>/dev/null || echo 0)
        if [ "$SIZE" -lt 10000000 ]; then
            rm -f "${KERNEL_TAR}.tmp"
            echo "ERRO: download falhou (${SIZE} bytes)."
            echo "Baixe manualmente e coloque em: $KERNEL_TAR"
            exit 1
        fi
        mv "${KERNEL_TAR}.tmp" "$KERNEL_TAR"
    fi
    echo "  Extraindo linux-${KERNEL_VER}.tar.xz para /tmp/ ..."
    tar -xf "$KERNEL_TAR" -C "/tmp/"
fi

# ── 5. Prepara kernel ─────────────────────────────────────────────────────────
NEEDS_PREPARE=0
if [ ! -f "$KERNEL_DIR/include/generated/autoconf.h" ]; then
    NEEDS_PREPARE=1
elif ! grep -q "^CONFIG_PREEMPT_RT=y" "$KERNEL_DIR/.config" 2>/dev/null; then
    echo "  .config sem PREEMPT_RT — regenerando..."
    NEEDS_PREPARE=1
fi

if [ "$NEEDS_PREPARE" = "1" ]; then
    cd "$KERNEL_DIR"
    rm -f .config

    echo "  Passo 1: defconfig"
    make ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- HOSTCC="$HOSTCC" LOCALVERSION="" \
        defconfig

    echo "  Passo 2: CONFIG_PREEMPT_RT"
    scripts/config --enable CONFIG_PREEMPT_RT
    make ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- HOSTCC="$HOSTCC" LOCALVERSION="" \
        olddefconfig

    grep -q "^CONFIG_PREEMPT_RT=y" .config || {
        echo "ERRO: CONFIG_PREEMPT_RT=y não foi aceito."
        grep "EXPERT\|PREEMPT" .config | head -5
        exit 1
    }
    echo "  ✓ CONFIG_PREEMPT_RT=y confirmado"

    echo "  Passo 3: modules_prepare"
    make ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- CC="$CC_RISCV" \
        HOSTCC="$HOSTCC" LOCALVERSION="" \
        scripts prepare modules_prepare -j"$(nproc)"

    cd "$CURDIR"
fi

# ── 6. Compila o módulo em /tmp (M= não pode ter espaços) ─────────────────────
echo "  Compilando módulo..."
rm -rf "$BUILD_TMPDIR"
mkdir -p "$BUILD_TMPDIR"
cp "$MODULE_DIR/Makefile" "$MODULE_DIR/so2_location.c" "$BUILD_TMPDIR/"

make -C "$KERNEL_DIR" M="$BUILD_TMPDIR" \
    ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- CC="$CC_RISCV" \
    HOSTCC="$HOSTCC" LOCALVERSION="" KBUILD_MODPOST_WARN=1 \
    modules

cp "$BUILD_TMPDIR/so2_location.ko" "$MODULE_KO"

[ -f "$MODULE_KO" ] || { echo "ERRO: so2_location.ko não gerado"; exit 1; }

# ── 7. Valida vermagic ────────────────────────────────────────────────────────
ACTUAL=$(strings "$MODULE_KO" | grep "^vermagic=" | sed 's/^vermagic=//')
echo "  vermagic gerado:   '$ACTUAL'"
echo "  vermagic esperado: '$EXPECTED_VERMAGIC'"
if [ "$ACTUAL" != "$EXPECTED_VERMAGIC" ]; then
    echo "ERRO: vermagic incorreto — o insmod vai falhar na VM"
    exit 1
fi
echo "  ✓ vermagic correto"
echo "✓ Módulo compilado: $MODULE_KO"
