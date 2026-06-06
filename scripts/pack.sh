#!/bin/bash
# scripts/pack.sh — empacota app_riscv + módulo de kernel no initramfs
#
# MUDANÇA P4: inclui so2_location.ko no initramfs e faz insmod no boot.
set -e

CURDIR="$1"
ROOTFS_DIR="$2"
APP_RISCV="$3"
INITRAMFS="$4"
OUTPUT="$5"
TESTS_CONFIG="$6"
MODE="$7"
NUM_MSGS="$8"
NUM_VMS="${9:-10}"

ROOTFS_ABS="$CURDIR/$ROOTFS_DIR"
APP_ABS="$CURDIR/$APP_RISCV"
INITRAMFS_ABS="$CURDIR/$INITRAMFS"
OUTPUT_ABS="$CURDIR/$OUTPUT"
TESTS_ABS="$CURDIR/$TESTS_CONFIG"
TMP_OUTPUT="/tmp/initramfs_output_$$.cpio"

# Caminho do módulo de kernel compilado
MODULE_KO="$CURDIR/src/kernel_module/so2_location.ko"

echo ">>> empacotando initramfs mode=$MODE msgs=$NUM_MSGS num_vms=$NUM_VMS..."

rm -rf "$ROOTFS_ABS"
mkdir -p "$ROOTFS_ABS"
cp "$INITRAMFS_ABS" /tmp/initramfs_so2.cpio
cd "$ROOTFS_ABS" && cpio -idv < /tmp/initramfs_so2.cpio 2>/dev/null || true

cp "$APP_ABS" "$ROOTFS_ABS/app"
chmod +x "$ROOTFS_ABS/app"

mkdir -p "$ROOTFS_ABS/test/communication"
cp "$TESTS_ABS" "$ROOTFS_ABS/test/communication/tests.csv"

# ── Copia módulo de kernel ──────────────────────────────────────────────
mkdir -p "$ROOTFS_ABS/lib/modules"
if [ -f "$MODULE_KO" ]; then
    cp "$MODULE_KO" "$ROOTFS_ABS/lib/modules/so2_location.ko"
    echo ">>> so2_location.ko incluído no initramfs"
else
    echo ">>> AVISO: so2_location.ko não encontrado em $MODULE_KO"
    echo ">>>        Execute 'make kernel-module' antes de pack."
    echo ">>>        Continuando sem módulo (LocationManager retornará x=0 y=0)."
fi

# ── Gera /so2_start.sh com insmod automático ────────────────────────────
# O vm_id é derivado do 5º byte do MAC de eth0, que o Makefile define como
# 00:00:00:00:<VM_ID>:00 (convenção mac_of() do projeto).
cat > "$ROOTFS_ABS/so2_start.sh" << EOF
#!/bin/sh
mkdir -p /sys /proc /dev
mount -t sysfs sysfs /sys 2>/dev/null
mount -t devtmpfs devtmpfs /dev 2>/dev/null
mount -t proc proc /proc 2>/dev/null
ip link set eth0 up
sleep 1

# Deriva vm_id do MAC de eth0 (byte 4, em decimal)
MAC=\$(cat /sys/class/net/eth0/address 2>/dev/null || echo "00:00:00:00:01:00")
VM_ID=\$(printf "%d" 0x\$(echo "\$MAC" | cut -d: -f5))
[ "\$VM_ID" -lt 1 ] || [ "\$VM_ID" -gt 24 ] && VM_ID=1

# Carrega módulo de kernel com o vm_id desta VM
if [ -f /lib/modules/so2_location.ko ]; then
    insmod /lib/modules/so2_location.ko vm_id=\$VM_ID && \
        echo "[VM\$VM_ID] Módulo carregado: \$(cat /proc/so2_location)" || \
        echo "[VM\$VM_ID] ERRO: insmod falhou (vermagic mismatch?) — posição será 0,0"
else
    echo "[VM\$VM_ID] AVISO: so2_location.ko ausente — posição será 0,0"
fi

export SO2_NUM_VMS=$NUM_VMS
/app eth0 $MODE $NUM_MSGS
poweroff -f
EOF

chmod +x "$ROOTFS_ABS/so2_start.sh"

# ── Sobrescreve /init para chamar so2_start.sh ──────────────────────────
# O /init original faz exec /bin/sh — nunca chamaria o so2_start.sh.
cat > "$ROOTFS_ABS/init" << 'ENDINIT'
#!/bin/sh
exec /so2_start.sh
ENDINIT
chmod +x "$ROOTFS_ABS/init"

cd "$ROOTFS_ABS" && find . | cpio -o -H newc > "$TMP_OUTPUT"
mv "$TMP_OUTPUT" "$OUTPUT_ABS"

echo "✓ $OUTPUT pronto"
ls -lh "$OUTPUT_ABS"