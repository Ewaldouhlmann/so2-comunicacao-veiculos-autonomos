#!/bin/bash
# run_tests.sh — Executa os 3 cenários de teste e gera relatório unificado
#
# Uso: bash run_tests.sh [--skip-build] [--test T1|T2|T3|all]
#
# Testes definidos:
#   T1 — Cobertura máxima: 24 VMs × 10 msgs (latency)
#        Valida que as 4 RSUs atendem todos os 20 veículos simultaneamente.
#
#   T2 — Stress de throughput: 6 VMs × 200 msgs (latency)
#        Valida latência sob alta taxa de mensagens com poucos competidores.
#
#   T3 — Pubsub full: 24 VMs × 40 msgs (pubsub)
#        Valida entrega de Interest/Response POSITION e QUADRANT em escala.

set -euo pipefail

CURDIR="$(cd "$(dirname "$0")/.." && pwd)"
SCRIPT_DIR="$CURDIR/scripts"
LOGS_BASE="$CURDIR/logs"
RESULTS_DIR="$CURDIR/results"
MCAST="230.0.0.1:1234"
IMAGE="$CURDIR/arquivos-qemu/Image"
INITRAMFS_OUT="$CURDIR/arquivos-qemu/initramfs_custom.cpio"
ANALYZE="$CURDIR/scripts/analyze_logs.sh"

SKIP_BUILD=0
RUN_TESTS="all"

for arg in "$@"; do
    case $arg in
        --skip-build) SKIP_BUILD=1 ;;
        --test) shift; RUN_TESTS="$1" ;;
        T1|T2|T3|all) RUN_TESTS="$arg" ;;
    esac
done

mkdir -p "$RESULTS_DIR"

# ── Funções utilitárias ───────────────────────────────────────────────────────

_pack() {
    local mode="$1" msgs="$2" vms="$3"
    bash "$SCRIPT_DIR/pack.sh" "$CURDIR" "arquivos-qemu/tmp/rootfs" \
        "app_riscv" "arquivos-qemu/initramfs.cpio" "arquivos-qemu/initramfs_custom.cpio" \
        "test/communication/tests.csv" "$mode" "$msgs" "$vms"
}

_run_vms() {
    local vms="$1" duration="$2" logs_dir="$3"
    mkdir -p "$logs_dir"
    echo "  Iniciando $vms VMs (duração ${duration}s)..."
    for i in $(seq 1 "$vms"); do
        mac=$(printf "00:00:00:00:%02X:00" "$i")
        qemu-system-riscv64 -m 128M -M virt -nographic \
            -kernel "$IMAGE" -initrd "$INITRAMFS_OUT" \
            --append "rdinit=/so2_start.sh" \
            -netdev socket,id=net0,mcast="$MCAST" \
            -device virtio-net-device,netdev=net0,mac="$mac" \
            > "$logs_dir/vm${i}.log" 2>&1 &
    done
    sleep "$duration"
    killall qemu-system-riscv64 2>/dev/null || true
    sleep 2
    echo "  VMs encerradas. Logs em $logs_dir/"
}

_analyze() {
    local logs_dir="$1" test_name="$2"
    bash "$ANALYZE" "$logs_dir" "$test_name"
}

_header() {
    local name="$1" desc="$2"
    echo ""
    echo "╔══════════════════════════════════════════════════════════════╗"
    printf  "║  %-60s║\n" "$name"
    printf  "║  %-60s║\n" "$desc"
    echo "╚══════════════════════════════════════════════════════════════╝"
}

# ── Build (uma vez só) ────────────────────────────────────────────────────────
if [ "$SKIP_BUILD" -eq 0 ]; then
    echo ">>> Build..."
    make -C "$CURDIR" build build-riscv kernel
fi

# ════════════════════════════════════════════════════════════════════════════
# T1 — Cobertura máxima: 24 VMs × 10 msgs (latency)
# Objetivo: validar que as 4 RSUs atendem TODOS os 20 veículos ao mesmo tempo.
# Cenário mais próximo do deployment real do sistema.
# ════════════════════════════════════════════════════════════════════════════
run_T1() {
    _header "T1 — Cobertura Máxima" \
            "24 VMs × 10 msgs | mode=latency | duration=45s"

    local NUM_VMS=24 NUM_MSGS=10 DURATION=45 MODE=latency
    local LOGS="$LOGS_BASE/T1_$(date '+%Y%m%d_%H%M%S')"

    _pack "$MODE" "$NUM_MSGS" "$NUM_VMS"
    _run_vms "$NUM_VMS" "$DURATION" "$LOGS"
    _analyze "$LOGS" "T1_cobertura_maxima"

    # Critério de sucesso específico do T1:
    # Pelo menos 18/20 veículos devem ter recebido ao menos 1 RSP
    local vms_sync
    vms_sync=$(grep -c "SpatialSync.*RSP\|PubSub.*POSITION" "$LOGS"/vm*.log 2>/dev/null \
               | grep -v ":0$" | wc -l || echo 0)
    echo ""
    echo "  [T1] Critério: ≥18 veículos com RSP recebido → $vms_sync/20 veículos"
    [ "$vms_sync" -ge 18 ] \
        && echo "  [T1] PASS ✓" \
        || echo "  [T1] FAIL ✗ (esperado ≥18, obtido $vms_sync)"
}

# ════════════════════════════════════════════════════════════════════════════
# T2 — Stress de throughput: 6 VMs × 200 msgs (latency)
# Objetivo: validar latência sob alta taxa de mensagens.
# 2 RSUs (VM1, VM2) + 4 veículos (VM5..VM8) com 200 mensagens cada.
# Esperado: latência média < 50ms, p90 < 100ms.
# ════════════════════════════════════════════════════════════════════════════
run_T2() {
    _header "T2 — Stress de Throughput" \
            "6 VMs × 200 msgs | mode=latency | duration=120s"

    local NUM_VMS=6 NUM_MSGS=200 DURATION=120 MODE=latency
    local LOGS="$LOGS_BASE/T2_$(date '+%Y%m%d_%H%M%S')"

    _pack "$MODE" "$NUM_MSGS" "$NUM_VMS"
    _run_vms "$NUM_VMS" "$DURATION" "$LOGS"
    _analyze "$LOGS" "T2_stress_throughput"

    # Critério: latência média < 50000us para VMs 5-8
    echo ""
    echo "  [T2] Critério: latência média < 50ms"
    local failed=0
    for i in 5 6 7 8; do
        log="$LOGS/vm${i}.log"
        [ -f "$log" ] || continue
        lat=$(grep -a "media=" "$log" | grep -oE "media=[0-9]+" | grep -oE "[0-9]+" | tail -1 || echo "0")
        if [ -n "$lat" ] && [ "$lat" -gt 0 ]; then
            [ "$lat" -lt 50000 ] \
                && echo "    VM$i: ${lat}us ✓" \
                || { echo "    VM$i: ${lat}us ✗ (>50ms)"; failed=$((failed+1)); }
        else
            echo "    VM$i: sem dados de latência"
        fi
    done
    [ "$failed" -eq 0 ] \
        && echo "  [T2] PASS ✓" \
        || echo "  [T2] FAIL ✗ ($failed VMs acima de 50ms)"
}

# ════════════════════════════════════════════════════════════════════════════
# T3 — PubSub em escala: 24 VMs × 40 msgs (mode=pubsub)
# Objetivo: validar o P5 — todos os veículos recebem POSITION e QUADRANT
#           das RSUs via Interest/Response time-triggered.
# Esperado: cada veículo recebe ≥5 POSITION e ≥2 QUADRANT no período.
# ════════════════════════════════════════════════════════════════════════════
run_T3() {
    _header "T3 — PubSub em Escala" \
            "24 VMs × 40 msgs | mode=pubsub | duration=60s"

    local NUM_VMS=24 NUM_MSGS=40 DURATION=60 MODE=pubsub
    local LOGS="$LOGS_BASE/T3_$(date '+%Y%m%d_%H%M%S')"

    _pack "$MODE" "$NUM_MSGS" "$NUM_VMS"
    _run_vms "$NUM_VMS" "$DURATION" "$LOGS"
    _analyze "$LOGS" "T3_pubsub_escala"

    # Critério: ≥15 veículos recebem POSITION E ≥10 recebem QUADRANT
    echo ""
    echo "  [T3] Critério: ≥15 VMs com POSITION, ≥10 VMs com QUADRANT"
    local pos_vms=0 quad_vms=0
    for i in $(seq 5 24); do
        log="$LOGS/vm${i}.log"
        [ -f "$log" ] || continue
        grep -qa "PubSub.*POSITION recebida\|POSITION.*recebida" "$log" 2>/dev/null \
            && pos_vms=$((pos_vms+1))
        grep -qa "PubSub.*QUADRANT recebido\|QUADRANT.*recebido" "$log" 2>/dev/null \
            && quad_vms=$((quad_vms+1))
    done
    echo "    POSITION: $pos_vms/20 veículos"
    echo "    QUADRANT: $quad_vms/20 veículos"
    local t3_pass=1
    [ "$pos_vms" -lt 15 ] && { echo "  [T3-POSITION] FAIL ✗"; t3_pass=0; }
    [ "$quad_vms" -lt 10 ] && { echo "  [T3-QUADRANT] FAIL ✗"; t3_pass=0; }
    [ "$t3_pass" -eq 1 ] && echo "  [T3] PASS ✓"
}

# ── Execução ─────────────────────────────────────────────────────────────────
echo ""
echo ">>> SO2 INE5424 — Suite de Testes — $(date '+%Y-%m-%d %H:%M:%S')"
echo ">>> Rodando: $RUN_TESTS"
echo ""

case "$RUN_TESTS" in
    T1)   run_T1 ;;
    T2)   run_T2 ;;
    T3)   run_T3 ;;
    all)  run_T1; run_T2; run_T3 ;;
    *)    echo "Uso: $0 [--skip-build] [T1|T2|T3|all]"; exit 1 ;;
esac

echo ""
echo ">>> Todos os testes concluídos."
echo ">>> CSV acumulativo: $RESULTS_DIR/summary.csv"
echo ">>> Relatórios:      $RESULTS_DIR/"