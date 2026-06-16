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

    # ── Sanidade pubsub em modo latency ──────────────────────────────────────
    # Em modo latency, SmartData não é instanciado. Presença de "SmartData" nos
    # logs indica interferência inesperada com o modo pubsub.
    echo ""
    echo "  [T1] Sanidade pubsub (esperado: todos 0 em modo latency):"
    local pubsub_active=0 vel_prod=0 pos_recv=0
    for i in $(seq 1 "$NUM_VMS"); do
        log="$LOGS/vm${i}.log"
        [ -f "$log" ] || continue
        grep -qaE "SmartData (PRODUCER|CONSUMER)" "$log" 2>/dev/null \
            && pubsub_active=$((pubsub_active + 1))
        grep -qa "PubSub-VELOCITY.*speed=" "$log" 2>/dev/null \
            && vel_prod=$((vel_prod + 1))
        grep -qa "PubSub.*POSITION recebida" "$log" 2>/dev/null \
            && pos_recv=$((pos_recv + 1))
    done
    echo "    VMs com SmartData ativo : $pubsub_active"
    echo "    VMs com VELOCITY prod   : $vel_prod"
    echo "    VMs com POSITION recv   : $pos_recv"
    [ "$pubsub_active" -gt 0 ] && \
        echo "  [T1] WARN: SmartData detectado em modo latency — interferência?"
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

# ════════════════════════════════════════════════════════════════════════════
# T4 — PubSub Role Validation: 8 VMs × 20 msgs (pubsub, 30s)
#
# VM1-4: RSUs → CONSUMER de VELOCITY + PRODUCER de POSITION/QUADRANT
# VM5-8: Veículos em quad=11 (mesma que VM1) → PRODUCER de VELOCITY +
#         CONSUMER de POSITION/QUADRANT
#
# Critérios:
#   ≥2/4 veículos produzem VELOCITY
#   ≥2/4 veículos recebem POSITION
#   RSU1 recebe VELOCITY de ≥1 veículo
#   Nenhum veículo produz POSITION (role separation)
# ════════════════════════════════════════════════════════════════════════════
run_T4() {
    _header "T4 — PubSub Role Validation" \
            "8 VMs x 20 msgs | mode=pubsub | duration=30s"

    local NUM_VMS=8 NUM_MSGS=20 DURATION=30 MODE=pubsub
    local LOGS="$LOGS_BASE/T4_$(date '+%Y%m%d_%H%M%S')"

    _pack "$MODE" "$NUM_MSGS" "$NUM_VMS"
    _run_vms "$NUM_VMS" "$DURATION" "$LOGS"
    _analyze "$LOGS" "T4_role_validation"

    echo ""
    echo "  [T4] Critérios de papel (roles P5):"

    # Critério 1: ≥2/4 veículos produziram VELOCITY
    # "[PubSub-VELOCITY VMx] speed=..."
    local vel_prod=0
    for i in 5 6 7 8; do
        log="$LOGS/vm${i}.log"
        [ -f "$log" ] || continue
        grep -qa "PubSub-VELOCITY VM${i}.*speed=" "$log" 2>/dev/null \
            && vel_prod=$((vel_prod + 1))
    done
    [ "$vel_prod" -ge 2 ] \
        && echo "    VELOCITY prod (veíc) : $vel_prod/4 ✓" \
        || echo "    VELOCITY prod (veíc) : $vel_prod/4 ✗ (esperado ≥2)"

    # Critério 2: ≥2/4 veículos receberam POSITION das RSUs
    # "[PubSub VMx] POSITION recebida: ..."
    local pos_recv=0
    for i in 5 6 7 8; do
        log="$LOGS/vm${i}.log"
        [ -f "$log" ] || continue
        grep -qa "PubSub.*POSITION recebida" "$log" 2>/dev/null \
            && pos_recv=$((pos_recv + 1))
    done
    [ "$pos_recv" -ge 2 ] \
        && echo "    POSITION recv (veíc) : $pos_recv/4 ✓" \
        || echo "    POSITION recv (veíc) : $pos_recv/4 ✗ (esperado ≥2)"

    # Critério 3: RSU1 recebeu VELOCITY de pelo menos 1 veículo
    # "[RCU-PubSub VM1] VELOCITY recebida: ..."
    local rsu_vel=0
    [ -f "$LOGS/vm1.log" ] && \
        grep -qa "VELOCITY recebida" "$LOGS/vm1.log" 2>/dev/null && rsu_vel=1
    [ "$rsu_vel" -eq 1 ] \
        && echo "    VELOCITY recv RSU1   : sim ✓" \
        || echo "    VELOCITY recv RSU1   : não ✗"

    # Critério 4 (negativo): nenhum veículo produz POSITION
    # "[..] POSITION response" só deve aparecer em logs de RSUs, nunca de veículos
    local pos_prod_veh=0
    for i in 5 6 7 8; do
        log="$LOGS/vm${i}.log"
        [ -f "$log" ] || continue
        grep -qa "POSITION response" "$log" 2>/dev/null \
            && pos_prod_veh=$((pos_prod_veh + 1))
    done
    [ "$pos_prod_veh" -eq 0 ] \
        && echo "    Veíc NÃO prod POS    : confirmado ✓" \
        || echo "    Veíc NÃO prod POS    : VIOLAÇÃO em $pos_prod_veh veíc ✗"

    local t4_pass=1
    [ "$vel_prod"     -lt 2 ] && t4_pass=0
    [ "$pos_recv"     -lt 2 ] && t4_pass=0
    [ "$rsu_vel"      -lt 1 ] && t4_pass=0
    [ "$pos_prod_veh" -gt 0 ] && t4_pass=0
    [ "$t4_pass" -eq 1 ] && echo "  [T4] PASS ✓" || echo "  [T4] FAIL ✗"
}

# ════════════════════════════════════════════════════════════════════════════
# T5 — Interest Deduplication: 5 VMs × 20 msgs (pubsub, 25s)
#
# Apenas VM1 (RSU quad=11) e VM5 (vehicle quad=11) estão no mesmo quadrante.
# VM2-4 (outros quads) têm Interests filtrados pela NIC de VM5 → só VM1 age.
#
# VM1 re-envia VELOCITY Interest cada 6s (period=2s × RESEND_FACTOR=3).
# VM5 deve logar "Interest DUPLICADO" sem criar nova thread de resposta.
#
# Critérios:
#   "Interest DUPLICADO" em vm5.log ≥1 vez → dedup detectado
#   "iniciando respostas periodicas" em vm5.log ≤1 vez → sem acumulação de threads
# ════════════════════════════════════════════════════════════════════════════
run_T5() {
    _header "T5 — Interest Deduplication" \
            "5 VMs x 20 msgs | mode=pubsub | duration=25s"

    local NUM_VMS=5 NUM_MSGS=20 DURATION=25 MODE=pubsub
    local LOGS="$LOGS_BASE/T5_$(date '+%Y%m%d_%H%M%S')"

    _pack "$MODE" "$NUM_MSGS" "$NUM_VMS"
    _run_vms "$NUM_VMS" "$DURATION" "$LOGS"
    _analyze "$LOGS" "T5_interest_dedup"

    echo ""
    echo "  [T5] Cenário: VM1(RSU quad=11) re-envia Interest a VM5 cada 6s"
    echo "  [T5] Critérios de deduplicação:"

    # Critério 1: "Interest DUPLICADO" em VM5 → re-envío detectado e deduplicado
    local dedup_count=0
    [ -f "$LOGS/vm5.log" ] && \
        dedup_count=$(grep -ac "Interest DUPLICADO" "$LOGS/vm5.log" 2>/dev/null || true)
    [ "$dedup_count" -ge 1 ] \
        && echo "    Interest DUPLICADO   : ${dedup_count}x em VM5 ✓" \
        || echo "    Interest DUPLICADO   : não detectado em VM5 ✗ (aguarda ≥6s)"

    # Critério 2: apenas 1 loop de resposta iniciado (sem threads acumuladas)
    # "iniciando respostas periodicas" deve aparecer 1x para VELOCITY em VM5
    local loop_starts=0
    [ -f "$LOGS/vm5.log" ] && \
        loop_starts=$(grep -ac "iniciando respostas periodicas" "$LOGS/vm5.log" 2>/dev/null || true)
    [ "$loop_starts" -le 1 ] \
        && echo "    Response threads VM5 : ${loop_starts} (≤1 esperado) ✓" \
        || echo "    Response threads VM5 : ${loop_starts} (>1 = threads acumuladas) ✗"

    local t5_pass=1
    [ "$dedup_count"  -lt 1 ] && t5_pass=0
    [ "$loop_starts"  -gt 1 ] && t5_pass=0
    [ "$t5_pass" -eq 1 ] && echo "  [T5] PASS ✓" || echo "  [T5] FAIL ✗"
}

# ════════════════════════════════════════════════════════════════════════════
# T6 — Quadrant Filter + PubSub: 8 VMs × 20 msgs (pubsub, 35s)
#
# 4 RSUs em quadrantes diferentes + 4 veículos todos em quad=11:
#   VM1 RSU quad=11 (+500,+500) | VM2 RSU quad=01 (-500,+500)
#   VM3 RSU quad=10 (+500,-500) | VM4 RSU quad=00 (-500,-500)
#   VM5-8 veículos quad=11 (posições: 100/200/400/300, 100/300/150/400)
#
# O filtro NIC bloqueia mensagens entre quadrantes diferentes:
#   VM1 recebe VELOCITY de VM5-8 (quad=11 → quad=11 ✓)
#   VM2 NÃO recebe VELOCITY (quad=01, veículos são quad=11 → DESCARTADO)
#   VM5 recebe QUADRANT de VM1 (quad=11 → quad=11 ✓), não de VM2/3/4
#
# Critérios:
#   ≥1 log com "DESCARTADO" → filtro ativo
#   VM1 recebe VELOCITY de ≥1 veículo
#   VM2 NÃO recebe VELOCITY
#   VM5 recebe QUADRANT
# ════════════════════════════════════════════════════════════════════════════
run_T6() {
    _header "T6 — Quadrant Filter + PubSub" \
            "8 VMs x 20 msgs | mode=pubsub | duration=35s"

    local NUM_VMS=8 NUM_MSGS=20 DURATION=35 MODE=pubsub
    local LOGS="$LOGS_BASE/T6_$(date '+%Y%m%d_%H%M%S')"

    _pack "$MODE" "$NUM_MSGS" "$NUM_VMS"
    _run_vms "$NUM_VMS" "$DURATION" "$LOGS"
    _analyze "$LOGS" "T6_quadrant_filter"

    echo ""
    echo "  [T6] Posições: VM5-8 quad=11 | VM1 RSU quad=11 | VM2-4 RSU outros quads"
    echo "  [T6] Critérios do filtro de quadrante:"

    # Critério 1: filtro ativo — "DESCARTADO" em pelo menos 1 log
    # Aparece quando NIC recebe frame de sender em quadrante diferente
    local filter_logs=0
    for i in $(seq 1 "$NUM_VMS"); do
        log="$LOGS/vm${i}.log"
        [ -f "$log" ] || continue
        grep -qa "DESCARTADO" "$log" 2>/dev/null && filter_logs=$((filter_logs + 1))
    done
    [ "$filter_logs" -ge 1 ] \
        && echo "    Filtro NIC ativo     : $filter_logs VM(s) com DESCARTADO ✓" \
        || echo "    Filtro NIC ativo     : não detectado ✗"

    # Critério 2: VM1 (quad=11) recebe VELOCITY dos veículos (mesmo quadrante)
    local vm1_vel=0
    [ -f "$LOGS/vm1.log" ] && \
        vm1_vel=$(grep -ac "VELOCITY recebida" "$LOGS/vm1.log" 2>/dev/null || true)
    [ "$vm1_vel" -ge 1 ] \
        && echo "    VM1 VELOCITY recv    : ${vm1_vel}x ✓" \
        || echo "    VM1 VELOCITY recv    : 0 ✗ (quad=11 com VM5-8)"

    # Critério 3 (negativo): VM2 (quad=01) NÃO recebe VELOCITY (veículos quad=11)
    local vm2_vel=0
    [ -f "$LOGS/vm2.log" ] && \
        vm2_vel=$(grep -ac "VELOCITY recebida" "$LOGS/vm2.log" 2>/dev/null || true)
    [ "$vm2_vel" -eq 0 ] \
        && echo "    VM2 NÃO recv VELOCITY: confirmado ✓ (quad=01, veíc são quad=11)" \
        || echo "    VM2 NÃO recv VELOCITY: VIOLAÇÃO ${vm2_vel}x ✗ — filtro inativo?"

    # Critério 4: VM5 (quad=11) recebe QUADRANT de VM1 (mesmo quadrante)
    local vm5_quad=0
    [ -f "$LOGS/vm5.log" ] && \
        grep -qa "QUADRANT recebido" "$LOGS/vm5.log" 2>/dev/null && vm5_quad=1
    [ "$vm5_quad" -eq 1 ] \
        && echo "    VM5 QUADRANT recv    : sim ✓" \
        || echo "    VM5 QUADRANT recv    : não ✗"

    local t6_pass=1
    [ "$filter_logs" -lt 1 ] && t6_pass=0
    [ "$vm1_vel"     -lt 1 ] && t6_pass=0
    [ "$vm2_vel"     -gt 0 ] && t6_pass=0
    [ "$vm5_quad"    -lt 1 ] && t6_pass=0
    [ "$t6_pass" -eq 1 ] && echo "  [T6] PASS ✓" || echo "  [T6] FAIL ✗"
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
    T4)   run_T4 ;;
    T5)   run_T5 ;;
    T6)   run_T6 ;;
    all)  run_T1; run_T2; run_T3; run_T4 ;;
    *)    echo "Uso: $0 [--skip-build] [T1|T2|T3|T4|T5|T6|all]"; exit 1 ;;
esac

echo ""
echo ">>> Todos os testes concluídos."
echo ">>> CSV acumulativo: $RESULTS_DIR/summary.csv"
echo ">>> Relatórios:      $RESULTS_DIR/"