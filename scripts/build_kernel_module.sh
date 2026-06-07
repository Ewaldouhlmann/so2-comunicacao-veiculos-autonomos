#!/bin/bash
# scripts/build_kernel_module.sh
# Compila so2_location.ko para RISC-V.
#
# Segue exatamente o tutorial do professor (lisha.ufsc.br):
#   curl linux-6.15.5.tar.xz
#   make ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- defconfig
#   scripts/config --enable CONFIG_PREEMPT_RT
#   make ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- -j$(nproc)   ← só headers/modules_prepare, não a Image inteira
#
# vermagic esperado: "6.15.5 SMP preempt_rt mod_unload riscv"
set -e

CURDIR="${1:-$(pwd)}"
MODULE_DIR="$CURDIR/kernel"
MODULE_KO="$MODULE_DIR/so2_location.ko"
KERNEL_VER="6.15.5"
KERNEL_DIR="$CURDIR/arquivos-qemu/linux-${KERNEL_VER}"
KERNEL_TAR="$CURDIR/arquivos-qemu/linux-${KERNEL_VER}.tar.xz"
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
    sudo apt-get install -y $MISSING 2>&1 | grep -E "install|already"
fi

# ── 2. Cross-compiler RISC-V ─────────────────────────────────────────────────
CC_RISCV=""
for ver in 14 13 12; do
    command -v riscv64-linux-gnu-gcc-${ver} &>/dev/null && CC_RISCV="riscv64-linux-gnu-gcc-${ver}" && break
done
[ -z "$CC_RISCV" ] && command -v riscv64-linux-gnu-gcc &>/dev/null && CC_RISCV="riscv64-linux-gnu-gcc"
if [ -z "$CC_RISCV" ]; then
    echo "  Instalando gcc-riscv64-linux-gnu..."
    sudo apt-get install -y gcc-riscv64-linux-gnu 2>&1 | grep -E "install|already"
    CC_RISCV="riscv64-linux-gnu-gcc"
fi
echo "  Cross-compiler: $($CC_RISCV --version | head -1)"

# ── 3. Kernel source ─────────────────────────────────────────────────────────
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
            echo ""
            echo "ERRO: download falhou (${SIZE} bytes)."
            echo "Baixe manualmente e coloque em: $KERNEL_TAR"
            echo "URL: https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-${KERNEL_VER}.tar.xz"
            exit 1
        fi
        mv "${KERNEL_TAR}.tmp" "$KERNEL_TAR"
    fi
    echo "  Extraindo linux-${KERNEL_VER}.tar.xz..."
    tar -xf "$KERNEL_TAR" -C "$CURDIR/arquivos-qemu/"
fi

# ── 4. Prepara kernel — segue tutorial do professor ──────────────────────────
NEEDS_PREPARE=0
if [ ! -f "$KERNEL_DIR/include/generated/autoconf.h" ]; then
    NEEDS_PREPARE=1
elif ! grep -q "^CONFIG_PREEMPT_RT=y" "$KERNEL_DIR/.config" 2>/dev/null; then
    echo "  .config sem PREEMPT_RT — regenerando..."
    NEEDS_PREPARE=1
fi

if [ "$NEEDS_PREPARE" = "1" ]; then
    echo "  Passo 1: defconfig (igual ao tutorial do professor)"
    cd "$KERNEL_DIR"
    rm -f .config

    make ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- HOSTCC=gcc LOCALVERSION="" \
        defconfig 2>&1 | tail -3

    echo "  Passo 2: habilitando CONFIG_PREEMPT_RT (igual ao tutorial do professor)"
    scripts/config --enable CONFIG_PREEMPT_RT

    # olddefconfig resolve dependências sem prompt interativo
    make ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- HOSTCC=gcc LOCALVERSION="" \
        olddefconfig 2>&1 | tail -3

    grep -q "^CONFIG_PREEMPT_RT=y" .config || {
        echo "ERRO: CONFIG_PREEMPT_RT=y não foi aceito."
        echo "      Verifique se CONFIG_EXPERT=y está no .config:"
        grep "EXPERT\|PREEMPT" .config | head -5
        exit 1
    }
    echo "  ✓ CONFIG_PREEMPT_RT=y confirmado"

    echo "  Passo 3: modules_prepare"
    make ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- CC="$CC_RISCV" \
        HOSTCC=gcc LOCALVERSION="" \
        scripts prepare modules_prepare -j"$(nproc)" 2>&1 | tail -5

    cd "$CURDIR"
fi

# ── 5. Compila o módulo ───────────────────────────────────────────────────────
echo "  Compilando módulo..."
make -C "$KERNEL_DIR" M="$MODULE_DIR" \
    ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- CC="$CC_RISCV" \
    HOSTCC=gcc LOCALVERSION="" KBUILD_MODPOST_WARN=1 \
    modules 2>&1 | grep -v "^make\[" | grep -v "^  SYNC\|^  LDS\|^  VDS\|^  UPD"

[ -f "$MODULE_KO" ] || { echo "ERRO: so2_location.ko não gerado"; exit 1; }

# ── 6. Valida vermagic ────────────────────────────────────────────────────────
ACTUAL=$(strings "$MODULE_KO" | grep "^vermagic=" | sed 's/^vermagic=//')
echo "  vermagic gerado:   '$ACTUAL'"
echo "  vermagic esperado: '$EXPECTED_VERMAGIC'"
if [ "$ACTUAL" != "$EXPECTED_VERMAGIC" ]; then
    echo "ERRO: vermagic incorreto — o insmod vai falhar na VM"
    echo "      Tente: make kernel-module-clean && make kernel-module"
    exit 1
fi
echo "  ✓ vermagic correto"
echo "✓ Módulo compilado: $MODULE_KO"
