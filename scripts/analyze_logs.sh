#!/bin/bash
# scripts/analyze_logs.sh — Analisa logs de uma execução de teste
# Uso: bash scripts/analyze_logs.sh <logs_dir> <test_name>
# Gera: results/report_<timestamp>_<test_name>.log
#       results/summary.csv  (append acumulativo)

LOGS_DIR="${1:-logs}"
TEST_NAME="${2:-unnamed}"
RESULTS_DIR="results"
TIMESTAMP=$(date '+%Y-%m-%d_%H:%M:%S')
REPORT="$RESULTS_DIR/report_${TIMESTAMP//:/-}_${TEST_NAME}.log"
SUMMARY="$RESULTS_DIR/summary.csv"

mkdir -p "$RESULTS_DIR"
TMPFILE=$(mktemp /tmp/so2_report_XXXXXX.txt)

# ── Coleta dados de cada VM ───────────────────────────────────────────────────
total_vms=0
vms_with_kernel=0
vms_quadrant_ok=0
vms_with_sync=0
vms_with_pubsub=0
total_msgs_sent=0
total_rsp_recv=0
lat_sum=0
lat_count=0
lat_min=999999999
lat_max=0

{
printf "================================================================\n"
printf "  SO2 INE5424 — Grupo A6 — Relatório de Teste\n"
printf "================================================================\n"
printf "  Teste      : %s\n" "$TEST_NAME"
printf "  Data/Hora  : %s\n" "$TIMESTAMP"
printf "  Logs em    : %s\n" "$LOGS_DIR"
printf "================================================================\n\n"
printf "%-6s %-10s %-12s %-10s %-12s %-12s\n" \
    "VM" "KernelMod" "QuadTest" "SyncMsgs" "Lat_med(us)" "PubSub"
printf "%s\n" "----------------------------------------------------------------------"
} > "$TMPFILE"

for log in $(ls "$LOGS_DIR"/vm*.log 2>/dev/null | sort -V); do
    [ -f "$log" ] || continue
    vm_id=$(basename "$log" .log | sed 's/vm//')
    total_vms=$((total_vms + 1))

    kernel_ok="NO"
    if grep -qaE "\[VM${vm_id}\] Módulo carregado|KernelModule.*OK" "$log" 2>/dev/null; then
        kernel_ok="YES"; vms_with_kernel=$((vms_with_kernel + 1))
    fi

    quad_result="---"
    quad_line=$(grep -a "QuadrantTest.*[0-9]/4" "$log" 2>/dev/null | tail -1 || true)
    if [ -n "$quad_line" ]; then
        score=$(echo "$quad_line" | grep -oE "[0-9]/4" | tail -1)
        quad_result="$score"
        [ "$score" = "4/4" ] && vms_quadrant_ok=$((vms_quadrant_ok + 1))
    fi

    sync_count=$(grep -ac "SpatialSync.*RSP\|PubSub.*POSITION\|PubSub.*QUADRANT" "$log" 2>/dev/null || true)
    [ "$sync_count" -gt 0 ] && vms_with_sync=$((vms_with_sync + 1))
    total_rsp_recv=$((total_rsp_recv + sync_count))

    sent=$(grep -ac "\[Sensor VM${vm_id}\] LOC\|SmartData CONSUMER.*Interest" "$log" 2>/dev/null || true)
    total_msgs_sent=$((total_msgs_sent + sent))

    lat_med="---"
    lat_line=$(grep -a "media=" "$log" 2>/dev/null | tail -1 || true)
    if [ -n "$lat_line" ]; then
        med=$(echo "$lat_line" | grep -oE "media=[0-9]+" | grep -oE "[0-9]+" || true)
        if [ -n "$med" ]; then
            lat_med="${med}us"
            lat_sum=$((lat_sum + med))
            lat_count=$((lat_count + 1))
            [ "$med" -lt "$lat_min" ] && lat_min=$med
            [ "$med" -gt "$lat_max" ] && lat_max=$med
        fi
    fi

    pubsub_ok="---"
    pos_count=$(grep -ac "PubSub.*POSITION recebida" "$log" 2>/dev/null || true)
    quad_ps=$(grep -ac "PubSub.*QUADRANT recebido" "$log" 2>/dev/null || true)
    if [ "$pos_count" -gt 0 ] || [ "$quad_ps" -gt 0 ]; then
        pubsub_ok="P${pos_count}/Q${quad_ps}"
        vms_with_pubsub=$((vms_with_pubsub + 1))
    fi

    printf "%-6s %-10s %-12s %-10s %-12s %-12s\n" \
        "VM$vm_id" "$kernel_ok" "$quad_result" "$sync_count" "$lat_med" "$pubsub_ok" \
        >> "$TMPFILE"
done

# ── Sumário ───────────────────────────────────────────────────────────────────
{
printf "\n================================================================\n"
printf "  SUMÁRIO — %s\n" "$TEST_NAME"
printf "================================================================\n"
printf "  VMs executadas    : %d\n"    "$total_vms"
printf "  Módulo kernel OK  : %d/%d\n" "$vms_with_kernel"  "$total_vms"
printf "  QuadrantTest 4/4  : %d/%d\n" "$vms_quadrant_ok"  "$total_vms"
printf "  VMs com sync      : %d/%d\n" "$vms_with_sync"    "$total_vms"
printf "  VMs com pubsub    : %d/%d\n" "$vms_with_pubsub"  "$total_vms"
printf "  Total msgs LOC    : %d\n"    "$total_msgs_sent"
printf "  Total RSP/POSITION: %d\n"    "$total_rsp_recv"
if [ "$lat_count" -gt 0 ]; then
    printf "  Latência média    : %d us\n"       $((lat_sum / lat_count))
    printf "  Latência min/max  : %d/%d us\n"    "$lat_min" "$lat_max"
fi
printf "\n  VEREDICTO:\n"
errors=0
[ "$vms_with_kernel" -lt "$total_vms" ] && {
    printf "  [FAIL] %d VM(s) sem módulo kernel\n" $((total_vms - vms_with_kernel))
    errors=$((errors + 1))
}
[ "$vms_quadrant_ok" -lt "$total_vms" ] && \
    printf "  [WARN] %d VM(s) com QuadrantTest < 4/4\n" $((total_vms - vms_quadrant_ok))
[ "$vms_with_sync" -eq 0 ] && [ "$vms_with_pubsub" -eq 0 ] && {
    printf "  [FAIL] Nenhuma VM recebeu mensagens\n"
    errors=$((errors + 1))
}
[ "$errors" -eq 0 ] && printf "  [PASS] Todos os critérios atendidos\n"
printf "\n  Relatório salvo em: %s\n" "$REPORT"
printf "================================================================\n"
} >> "$TMPFILE"

# Exibe e salva
cat "$TMPFILE" | tee "$REPORT"
rm -f "$TMPFILE"

# ── CSV acumulativo ───────────────────────────────────────────────────────────
[ ! -f "$SUMMARY" ] && \
    echo "timestamp,test_name,total_vms,kernel_ok,quad_ok,vms_sync,vms_pubsub,msgs_sent,rsp_recv,lat_avg_us,lat_min_us,lat_max_us" \
    > "$SUMMARY"

lat_avg_csv=0
[ "$lat_count" -gt 0 ] && lat_avg_csv=$((lat_sum / lat_count))
lat_min_csv=0; [ "$lat_min" -lt 999999999 ] && lat_min_csv=$lat_min
lat_max_csv=${lat_max:-0}

echo "$TIMESTAMP,$TEST_NAME,$total_vms,$vms_with_kernel,$vms_quadrant_ok,$vms_with_sync,$vms_with_pubsub,$total_msgs_sent,$total_rsp_recv,$lat_avg_csv,$lat_min_csv,$lat_max_csv" \
    >> "$SUMMARY"

echo ""
echo "CSV acumulativo: $SUMMARY"