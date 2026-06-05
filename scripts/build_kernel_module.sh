#!/bin/bash
# scripts/build_kernel_module.sh
# Compila so2_location.ko para RISC-V usando o kernel source 6.15.5.
# Todas as dependências são instaladas automaticamente.
set -e

CURDIR="${1:-$(pwd)}"
MODULE_DIR="$CURDIR/src/kernel_module"
MODULE_KO="$MODULE_DIR/so2_location.ko"
KERNEL_VER="6.15.5"
KERNEL_DIR="$CURDIR/arquivos-qemu/linux-${KERNEL_VER}"
KERNEL_TAR="$CURDIR/arquivos-qemu/linux-${KERNEL_VER}.tar.xz"

if [ -f "$MODULE_KO" ]; then
    echo "✓ so2_location.ko já existe"
    exit 0
fi

echo ">>> Compilando so2_location.ko (kernel $KERNEL_VER)..."

# ── 1. Instala dependências do host automaticamente ───────────────────────────
echo "  Verificando dependências..."
MISSING=""
for pkg in bison flex libssl-dev libelf-dev bc; do
    if ! dpkg -l "$pkg" 2>/dev/null | grep -q "^ii"; then
        MISSING="$MISSING $pkg"
    fi
done
if [ -n "$MISSING" ]; then
    echo "  Instalando:$MISSING"
    sudo apt-get install -y $MISSING 2>&1 | grep -E "install|already"
fi

# ── 2. Detecta cross-compiler RISC-V ─────────────────────────────────────────
# Prefere versões mais recentes (>= 12) que funcionam melhor com kernel 6.15
CC_RISCV=""
for ver in 14 13 12; do
    if command -v riscv64-linux-gnu-gcc-${ver} &>/dev/null; then
        CC_RISCV="riscv64-linux-gnu-gcc-${ver}"
        break
    fi
done
# Fallback para o padrão do sistema
if [ -z "$CC_RISCV" ] && command -v riscv64-linux-gnu-gcc &>/dev/null; then
    CC_RISCV="riscv64-linux-gnu-gcc"
fi
if [ -z "$CC_RISCV" ]; then
    echo "  Instalando gcc-riscv64-linux-gnu..."
    sudo apt-get install -y gcc-riscv64-linux-gnu 2>&1 | grep -E "install|already"
    CC_RISCV="riscv64-linux-gnu-gcc"
fi
echo "  Cross-compiler: $($CC_RISCV --version | head -1)"

# ── 3. Baixa kernel source se necessário ─────────────────────────────────────
if [ ! -d "$KERNEL_DIR" ]; then
    if [ ! -f "$KERNEL_TAR" ]; then
        echo "  Baixando linux-${KERNEL_VER}.tar.xz (~140MB)..."
        wget -q --show-progress \
            "https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-${KERNEL_VER}.tar.xz" \
            -O "$KERNEL_TAR"
    fi
    echo "  Extraindo..."
    tar -xf "$KERNEL_TAR" -C "$CURDIR/arquivos-qemu/"
fi

# ── 4. Prepara o kernel para compilação de módulos externos ──────────────────
if [ ! -f "$KERNEL_DIR/include/generated/autoconf.h" ]; then
    echo "  Preparando kernel (olddefconfig + modules_prepare)..."
    cd "$KERNEL_DIR"

    # .config mínimo para RISC-V com suporte a módulos
    cat > .config << 'EOF'
CONFIG_RISCV=y
CONFIG_64BIT=y
CONFIG_MODULES=y
CONFIG_MODULE_UNLOAD=y
CONFIG_PROC_FS=y
CONFIG_HZ_100=y
CONFIG_HZ=100
CONFIG_KALLSYMS=y
CONFIG_PRINTK=y
EOF

    # CRÍTICO: HOSTCC=gcc garante que ferramentas do host (bison/flex/kconfig)
    # usam o compilador x86 local, não o cross-compiler RISC-V.
    # Sem isso, o scripts/kconfig/parser.tab.h (gerado pelo bison) falha.
    make ARCH=riscv \
        CROSS_COMPILE=riscv64-linux-gnu- \
        CC="$CC_RISCV" \
        HOSTCC=gcc \
        LOCALVERSION="" \
        olddefconfig 2>&1 | tail -3

    make ARCH=riscv \
        CROSS_COMPILE=riscv64-linux-gnu- \
        CC="$CC_RISCV" \
        HOSTCC=gcc \
        LOCALVERSION="" \
        scripts prepare modules_prepare -j"$(nproc)" 2>&1 | tail -5

    cd "$CURDIR"
fi

# ── 5. Compila o módulo ───────────────────────────────────────────────────────
echo "  Compilando módulo..."
make -C "$KERNEL_DIR" \
    M="$MODULE_DIR" \
    ARCH=riscv \
    CROSS_COMPILE=riscv64-linux-gnu- \
    CC="$CC_RISCV" \
    HOSTCC=gcc \
    LOCALVERSION="" \
    KBUILD_MODPOST_WARN=1 \
    modules 2>&1 | grep -v "^make\[" | grep -v "^  SYNC\|^  LDS\|^  VDS\|^  UPD"

if [ ! -f "$MODULE_KO" ]; then
    echo "ERRO: so2_location.ko não gerado"
    exit 1
fi

echo "✓ Módulo compilado:"
file "$MODULE_KO"