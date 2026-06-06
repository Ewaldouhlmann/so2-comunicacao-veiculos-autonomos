#!/bin/bash
# scripts/build_kernel_module.sh
# Compila so2_location.ko para RISC-V usando o kernel source 6.15.5.
# Todas as dependências são instaladas automaticamente.
#
# VERMAGIC alvo: "6.15.5 SMP preempt_rt mod_unload riscv"
# Requer CONFIG_SMP=y + CONFIG_PREEMPT_RT=y + CONFIG_EXPERT=y
set -e

CURDIR="${1:-$(pwd)}"
MODULE_DIR="$CURDIR/src/kernel_module"
MODULE_KO="$MODULE_DIR/so2_location.ko"
KERNEL_VER="6.15.5"
KERNEL_DIR="$CURDIR/arquivos-qemu/linux-${KERNEL_VER}"
KERNEL_TAR="$CURDIR/arquivos-qemu/linux-${KERNEL_VER}.tar.xz"
EXPECTED_VERMAGIC="6.15.5 SMP preempt_rt mod_unload riscv"

# Verifica se o .ko existente já tem o vermagic correto
if [ -f "$MODULE_KO" ]; then
    ACTUAL_VERMAGIC=$(strings "$MODULE_KO" | grep "^vermagic=" | sed 's/^vermagic=//')
    if [ "$ACTUAL_VERMAGIC" = "$EXPECTED_VERMAGIC" ]; then
        echo "✓ so2_location.ko já existe com vermagic correto"
        exit 0
    else
        echo "  AVISO: vermagic incorreto: '$ACTUAL_VERMAGIC'"
        echo "  Esperado:                  '$EXPECTED_VERMAGIC'"
        echo "  Recompilando..."
        rm -f "$MODULE_KO"
    fi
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
CC_RISCV=""
for ver in 14 13 12; do
    if command -v riscv64-linux-gnu-gcc-${ver} &>/dev/null; then
        CC_RISCV="riscv64-linux-gnu-gcc-${ver}"
        break
    fi
done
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
# Sempre verifica se o .config atual produzirá o vermagic correto.
# Se o .config existir mas sem SMP/PREEMPT_RT, regera do zero.
NEEDS_PREPARE=0
if [ ! -f "$KERNEL_DIR/include/generated/autoconf.h" ]; then
    NEEDS_PREPARE=1
else
    # Checa se as flags críticas estão ativas no .config atual
    if ! grep -q "^CONFIG_SMP=y" "$KERNEL_DIR/.config" 2>/dev/null || \
       ! grep -q "^CONFIG_PREEMPT_RT=y" "$KERNEL_DIR/.config" 2>/dev/null; then
        echo "  .config existente sem SMP/PREEMPT_RT — regenerando..."
        NEEDS_PREPARE=1
    fi
fi

if [ "$NEEDS_PREPARE" = "1" ]; then
    echo "  Preparando kernel (olddefconfig + modules_prepare)..."
    cd "$KERNEL_DIR"

    # CRÍTICO: deletar .config antes de reescrever — olddefconfig preserva
    # opções explicitamente desabilitadas (ex: # CONFIG_SMP is not set),
    # então um .config parcial antigo corromperia o vermagic.
    rm -f .config

    # .config com vermagic alvo: "6.15.5 SMP preempt_rt mod_unload riscv"
    # CONFIG_EXPERT=y  → habilita PREEMPT_RT no menu Kconfig
    # CONFIG_SMP=y     → adiciona "SMP" ao vermagic
    # CONFIG_PREEMPT_RT=y → adiciona "preempt_rt" ao vermagic
    cat > .config << 'EOF'
CONFIG_RISCV=y
CONFIG_64BIT=y
CONFIG_MMU=y
CONFIG_SMP=y
CONFIG_MODULES=y
CONFIG_MODULE_UNLOAD=y
CONFIG_PROC_FS=y
CONFIG_HZ_100=y
CONFIG_HZ=100
CONFIG_KALLSYMS=y
CONFIG_PRINTK=y
CONFIG_EXPERT=y
CONFIG_PREEMPT_RT=y
EOF

    # CRÍTICO: HOSTCC=gcc garante que ferramentas do host (bison/flex/kconfig)
    # usam o compilador x86 local, não o cross-compiler RISC-V.
    make ARCH=riscv \
        CROSS_COMPILE=riscv64-linux-gnu- \
        CC="$CC_RISCV" \
        HOSTCC=gcc \
        LOCALVERSION="" \
        olddefconfig 2>&1 | tail -3

    # Verifica se SMP e PREEMPT_RT foram aceitos pelo olddefconfig
    if ! grep -q "^CONFIG_SMP=y" .config; then
        echo "ERRO: CONFIG_SMP=y foi rejeitado pelo olddefconfig"
        grep "SMP" .config | head -3
        exit 1
    fi
    if ! grep -q "^CONFIG_PREEMPT_RT=y" .config; then
        echo "ERRO: CONFIG_PREEMPT_RT=y foi rejeitado pelo olddefconfig"
        grep "PREEMPT" .config | head -5
        exit 1
    fi
    echo "  ✓ CONFIG_SMP=y e CONFIG_PREEMPT_RT=y confirmados no .config"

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

# ── 6. Valida vermagic do .ko gerado ─────────────────────────────────────────
ACTUAL_VERMAGIC=$(strings "$MODULE_KO" | grep "^vermagic=" | sed 's/^vermagic=//')
echo "  vermagic gerado:  '$ACTUAL_VERMAGIC'"
echo "  vermagic esperado: '$EXPECTED_VERMAGIC'"
if [ "$ACTUAL_VERMAGIC" != "$EXPECTED_VERMAGIC" ]; then
    echo "ERRO: vermagic incorreto! O insmod vai falhar."
    echo "      Verifique CONFIG_SMP e CONFIG_PREEMPT_RT no .config"
    exit 1
fi
echo "  ✓ vermagic correto"

echo "✓ Módulo compilado:"
file "$MODULE_KO"