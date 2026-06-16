# =============================================================================
# Makefile — INE5424 SO2 / 2026-1 — Grupo A6
# =============================================================================
#
# Targets principais:
#   make            → build x86 + RISC-V + kernel + pack + test-all
#   make test-all   → roda T1 + T2 + T3 em sequência, gera relatório unificado
#   make test-T1    → 24 VMs × 10 msgs  | latency  | cobre todos os veículos
#   make test-T2    → 6  VMs × 200 msgs | latency  | stress de throughput
#   make test-T3    → 24 VMs × 40 msgs  | pubsub   | valida P5 em escala
#   make build      → só x86
#   make build-riscv→ só RISC-V
#   make kernel     → só módulo kernel
#   make analyze LOGS=logs/T1 NAME=T1_rerun  → reanálise de logs existentes
#   make kill       → mata todas as VMs QEMU
#   make clean      → remove binários gerados (preserva Image e initramfs.cpio)
# =============================================================================

CXX       := g++
CXX_RISCV := riscv64-linux-gnu-g++
CXXFLAGS  := -std=c++20 -Wall -Wextra -w -pthread \
             -Ilib/core -Ilib/network -Ilib/protocol -Ilib/time -Iapp
CXXFLAGS_RISCV := -std=c++20 -static -w -pthread \
             -Ilib/core -Ilib/network -Ilib/protocol -Ilib/time -Iapp

SRCS := src/ethernet.cpp \
        src/engine_shm.cpp \
        src/engine_socket.cpp \
        src/nic.cpp \
        src/message.cpp \
        src/communicator.cpp \
        src/protocol.cpp \
        src/clock_manager.cpp \
        src/location_manager.cpp \
        app/main.cpp

APP       := app_bin
APP_RISCV := app_riscv

QEMU_DIR      := arquivos-qemu
INITRAMFS     := $(QEMU_DIR)/initramfs.cpio
INITRAMFS_OUT := $(QEMU_DIR)/initramfs_custom.cpio
IMAGE         := $(QEMU_DIR)/Image
MCAST         := 230.0.0.1:1234
LOGS_DIR      := logs
RESULTS_DIR   := results
KERNEL_KO     := kernel/so2_location.ko

# Durações por teste (override: make test-T2 T2_DURATION=90)
T1_VMS      ?= 24
T1_MSGS     ?= 10
T1_DURATION ?= 90
T1_MODE     ?= latency

T2_VMS      ?= 6
T2_MSGS     ?= 200
T2_DURATION ?= 160
T2_MODE     ?= latency

T3_VMS      ?= 24
T3_MSGS     ?= 40
T3_DURATION ?= 60
T3_MODE     ?= pubsub

# T4 — PubSub Role Validation (8 VMs: 4 RSUs + 4 vehicles, todos quad=11 com VM1)
# Verifica: veículos produzem VELOCITY + consomem POSITION/QUADRANT;
#           RSU1 consome VELOCITY; nenhum veículo produz POSITION.
T4_VMS      ?= 8
T4_MSGS     ?= 20
T4_DURATION ?= 30
T4_MODE     ?= pubsub

# T5 — Interest Deduplication (5 VMs: VM1 RSU quad=11 + VM5 vehicle quad=11)
# Apenas VM1 e VM5 estão no mesmo quadrante. VM1 re-envia VELOCITY Interest
# a cada period×3=6s. VM5 deve logar "DUPLICADO" sem criar thread extra.
T5_VMS      ?= 5
T5_MSGS     ?= 20
T5_DURATION ?= 25
T5_MODE     ?= pubsub

# T6 — Quadrant Filter + PubSub (8 VMs: 4 RSUs em 4 quads + 4 vehicles quad=11)
# RSU2/3/4 (quad=01/10/00) têm Interests filtrados pela NIC em VM5-8 (quad=11).
# Critério: "DESCARTADO" aparece, VM1 recebe VELOCITY, VM2 não recebe nada.
T6_VMS      ?= 8
T6_MSGS     ?= 20
T6_DURATION ?= 35
T6_MODE     ?= pubsub

# Para 'make analyze'
LOGS ?= logs
NAME ?= manual

# =============================================================================
.PHONY: all build build-riscv kernel pack \
        test-all test-T1 test-T2 test-T3 test-T4 test-T5 test-T6 \
        analyze kill clean

# =============================================================================
# Default: build tudo e roda test-all
# =============================================================================
all: build build-riscv kernel test-all

# =============================================================================
# Compilação
# =============================================================================
build:
	$(CXX) $(CXXFLAGS) $(SRCS) -o $(APP)
	@echo "✓ $(APP) compilado (x86)"

build-riscv:
	$(CXX_RISCV) $(CXXFLAGS_RISCV) $(SRCS) -o $(APP_RISCV)
	@echo "✓ $(APP_RISCV) compilado (RISC-V)"
	@file $(APP_RISCV)

kernel: $(KERNEL_KO)
$(KERNEL_KO): kernel/so2_location.c kernel/Makefile
	@bash scripts/build_kernel_module.sh "$(CURDIR)"

# =============================================================================
# Pack interno — não chame diretamente; use _pack via test targets
# =============================================================================
_pack-%:
	@bash scripts/pack.sh "$(CURDIR)" "arquivos-qemu/tmp/rootfs" \
	    "$(APP_RISCV)" "$(INITRAMFS)" "$(INITRAMFS_OUT)" \
	    "test/communication/tests.csv" \
	    "$($*_MODE)" "$($*_MSGS)" "$($*_VMS)"

# =============================================================================
# Macro interna para lançar VMs
# _launch_vms NUM_VMS LOGS_SUBDIR
# =============================================================================
define _launch_vms
	@mkdir -p $(LOGS_DIR)/$(2)
	@for i in $$(seq 1 $(1)); do \
		mac=$$(printf "00:00:00:00:%02X:00" $$i); \
		qemu-system-riscv64 -m 128M -M virt -nographic \
			-kernel $(IMAGE) -initrd $(INITRAMFS_OUT) \
			--append "rdinit=/so2_start.sh" \
			-netdev socket,id=net0,mcast=$(MCAST) \
			-device virtio-net-device,netdev=net0,mac=$$mac \
			> $(LOGS_DIR)/$(2)/vm$$i.log 2>&1 & \
	done
endef

# =============================================================================
# T1 — Cobertura máxima: 24 VMs × 10 msgs (latency)
#
# Objetivo: verificar que as 4 RSUs atendem todos os 20 veículos
#           ao mesmo tempo sem perder mensagens.
# Critério: ≥18/20 veículos recebem ao menos 1 RSP das RSUs.
# =============================================================================
test-T1: build-riscv kernel
	@$(MAKE) _pack-T1
	@echo ""
	@echo "╔══════════════════════════════════════════════════════════════╗"
	@echo "║  T1 — Cobertura Máxima                                       ║"
	@echo "║  $(T1_VMS) VMs × $(T1_MSGS) msgs | mode=$(T1_MODE) | $(T1_DURATION)s               ║"
	@echo "╚══════════════════════════════════════════════════════════════╝"
	$(call _launch_vms,$(T1_VMS),T1)
	@echo "  VMs iniciadas. Aguardando $(T1_DURATION)s..."
	@sleep $(T1_DURATION)
	@$(MAKE) kill
	@sleep 2
	@bash scripts/analyze_logs.sh "$(LOGS_DIR)/T1" "T1_cobertura_maxima"

# =============================================================================
# T2 — Stress de throughput: 6 VMs × 200 msgs (latency)
#
# Objetivo: validar que a latência se mantém estável sob alta taxa de
#           mensagens contínuas (200 msgs × 500ms = 100s de transmissão).
# Duração mínima necessária: boot(~12s) + envio(100s) + espera(15s) = 127s
#   → T2_DURATION=160 garante margem para stats.print() executar.
# Critério: latência média < 50ms para cada veículo (VMs 5-6).
# =============================================================================
test-T2: build-riscv kernel
	@$(MAKE) _pack-T2
	@echo ""
	@echo "╔══════════════════════════════════════════════════════════════╗"
	@echo "║  T2 — Stress de Throughput                                   ║"
	@echo "║  $(T2_VMS) VMs × $(T2_MSGS) msgs | mode=$(T2_MODE) | $(T2_DURATION)s              ║"
	@echo "╚══════════════════════════════════════════════════════════════╝"
	$(call _launch_vms,$(T2_VMS),T2)
	@echo "  VMs iniciadas. Aguardando $(T2_DURATION)s..."
	@sleep $(T2_DURATION)
	@$(MAKE) kill
	@sleep 2
	@bash scripts/analyze_logs.sh "$(LOGS_DIR)/T2" "T2_stress_throughput"

# =============================================================================
# T3 — PubSub em escala: 24 VMs × 40 msgs (pubsub)
#
# Objetivo: validar o P5 — todos os veículos enviam Interest e recebem
#           ResponseMsg de POSITION e QUADRANT das RSUs.
# Critério: ≥15/20 veículos recebem POSITION e ≥10/20 recebem QUADRANT.
# =============================================================================
test-T3: build-riscv kernel
	@$(MAKE) _pack-T3
	@echo ""
	@echo "╔══════════════════════════════════════════════════════════════╗"
	@echo "║  T3 — PubSub em Escala (P5)                                  ║"
	@echo "║  $(T3_VMS) VMs × $(T3_MSGS) msgs | mode=$(T3_MODE) | $(T3_DURATION)s               ║"
	@echo "╚══════════════════════════════════════════════════════════════╝"
	$(call _launch_vms,$(T3_VMS),T3)
	@echo "  VMs iniciadas. Aguardando $(T3_DURATION)s..."
	@sleep $(T3_DURATION)
	@$(MAKE) kill
	@sleep 2
	@bash scripts/analyze_logs.sh "$(LOGS_DIR)/T3" "T3_pubsub_escala"

# =============================================================================
# T4 — PubSub Role Validation: 8 VMs × 20 msgs (pubsub)
#
# Objetivo: verificar que os papéis P5 estão corretos:
#   Veículos (VM5-8, quad=11): PRODUCER de VELOCITY + CONSUMER de POSITION/QUADRANT
#   RSUs     (VM1-4)         : CONSUMER de VELOCITY + PRODUCER de POSITION/QUADRANT
#
# Critérios:
#   ≥2/4 veículos produzem VELOCITY (producer ativo)
#   ≥2/4 veículos recebem POSITION das RSUs (consumer ativo)
#   RSU1 recebe VELOCITY de pelo menos 1 veículo (fluxo end-to-end)
#   Nenhum veículo loga "POSITION response" (só RSUs produzem POSITION)
# =============================================================================
test-T4: build-riscv kernel
	@$(MAKE) _pack-T4
	@echo ""
	@echo "╔══════════════════════════════════════════════════════════════╗"
	@echo "║  T4 — PubSub Role Validation                                 ║"
	@echo "║  $(T4_VMS) VMs × $(T4_MSGS) msgs | mode=$(T4_MODE) | $(T4_DURATION)s               ║"
	@echo "║  VM1-4(RSU)=CONSUMER(VEL)+PRODUCER(POS/QUAD)                ║"
	@echo "║  VM5-8(Veíc,quad=11)=PRODUCER(VEL)+CONSUMER(POS/QUAD)       ║"
	@echo "╚══════════════════════════════════════════════════════════════╝"
	$(call _launch_vms,$(T4_VMS),T4)
	@echo "  VMs iniciadas. Aguardando $(T4_DURATION)s..."
	@sleep $(T4_DURATION)
	@$(MAKE) kill
	@sleep 2
	@bash scripts/analyze_logs.sh "$(LOGS_DIR)/T4" "T4_role_validation"

# =============================================================================
# T5 — Interest Deduplication: 5 VMs × 20 msgs (pubsub)
#
# Objetivo: verificar que Interests repetidos do mesmo consumer não acumulam
#           threads de resposta no PRODUCER.
#
# Cenário: VM1 (RSU quad=11) e VM5 (vehicle quad=11) — únicos no mesmo quad.
#   t=0s : VM1 envia VELOCITY Interest → VM5 loga "NOVO" + inicia 1 thread
#   t=6s : VM1 re-envia (period×3=6s)  → VM5 loga "DUPLICADO", sem nova thread
#   t=12,18,24s: re-envios adicionais  → mais "DUPLICADO", thread única continua
#
# Critérios:
#   "Interest DUPLICADO" em VM5 ≥1 vez (dedup funcionou)
#   "iniciando respostas periodicas" em VM5 ≤1 vez (sem threads acumuladas)
# =============================================================================
test-T5: build-riscv kernel
	@$(MAKE) _pack-T5
	@echo ""
	@echo "╔══════════════════════════════════════════════════════════════╗"
	@echo "║  T5 — Interest Deduplication                                 ║"
	@echo "║  $(T5_VMS) VMs × $(T5_MSGS) msgs | mode=$(T5_MODE) | $(T5_DURATION)s               ║"
	@echo "║  VM1(RSU quad=11) re-envia Interest a VM5 a cada 6s         ║"
	@echo "║  VM5 deve deduplicar sem criar threads extras                ║"
	@echo "╚══════════════════════════════════════════════════════════════╝"
	$(call _launch_vms,$(T5_VMS),T5)
	@echo "  VMs iniciadas. Aguardando $(T5_DURATION)s..."
	@sleep $(T5_DURATION)
	@$(MAKE) kill
	@sleep 2
	@bash scripts/analyze_logs.sh "$(LOGS_DIR)/T5" "T5_interest_dedup"

# =============================================================================
# T6 — Quadrant Filter + PubSub: 8 VMs × 20 msgs (pubsub)
#
# Objetivo: verificar que o filtro de quadrante na NIC bloqueia mensagens
#           de agentes em quadrantes diferentes.
#
# Cenário (posições iniciais do kernel module):
#   VM1: RSU quad=11  |  VM2: RSU quad=01  |  VM3: RSU quad=10  |  VM4: RSU quad=00
#   VM5-8: Veículos todos em quad=11
#
# Esperado:
#   VM1 (quad=11) recebe VELOCITY de VM5-8 (mesmo quad) ✓
#   VM2 (quad=01) NÃO recebe VELOCITY — veículos são quad=11, filtrados ✗
#   "DESCARTADO" nos logs confirma filtro ativo
#   VM5-8 recebem QUADRANT de VM1 (quad=11), não de VM2/3/4 (outros quads)
#
# Critérios:
#   ≥1 log com "DESCARTADO" (filtro ativo)
#   VM1 recebe VELOCITY de ≥1 veículo
#   VM2 NÃO recebe VELOCITY
#   VM5 recebe QUADRANT
# =============================================================================
test-T6: build-riscv kernel
	@$(MAKE) _pack-T6
	@echo ""
	@echo "╔══════════════════════════════════════════════════════════════╗"
	@echo "║  T6 — Quadrant Filter + PubSub                               ║"
	@echo "║  $(T6_VMS) VMs × $(T6_MSGS) msgs | mode=$(T6_MODE) | $(T6_DURATION)s               ║"
	@echo "║  VM5-8 quad=11 → só recebem/enviam para VM1(quad=11)        ║"
	@echo "║  VM2/3/4 ficam sem veículos → sem VELOCITY recv              ║"
	@echo "╚══════════════════════════════════════════════════════════════╝"
	$(call _launch_vms,$(T6_VMS),T6)
	@echo "  VMs iniciadas. Aguardando $(T6_DURATION)s..."
	@sleep $(T6_DURATION)
	@$(MAKE) kill
	@sleep 2
	@bash scripts/analyze_logs.sh "$(LOGS_DIR)/T6" "T6_quadrant_filter"

# =============================================================================
# test-all — roda T1 + T2 + T3 + T4 em sequência
# (T5 e T6 são focados — executar separadamente com make test-T5 / test-T6)
# =============================================================================
test-all: build build-riscv kernel
	@echo ""
	@echo "================================================================"
	@echo "  SO2 Grupo A6 — Suite Completa de Testes"
	@echo "  $(shell date '+%Y-%m-%d %H:%M:%S')"
	@echo "================================================================"
	@$(MAKE) test-T1
	@$(MAKE) test-T2
	@$(MAKE) test-T3
	@$(MAKE) test-T4
	@echo ""
	@echo "================================================================"
	@echo "  Suite concluída. CSV acumulativo: $(RESULTS_DIR)/summary.csv"
	@echo "  Relatórios:  $(RESULTS_DIR)/"
	@echo "  Testes focados: make test-T5 (dedup) / make test-T6 (filtro)"
	@echo "================================================================"

# =============================================================================
# analyze — reanálise de logs já existentes sem rodar VMs
# Uso: make analyze LOGS=logs/T1 NAME=T1_rerun
# =============================================================================
analyze:
	@bash scripts/analyze_logs.sh "$(LOGS)" "$(NAME)"

# =============================================================================
# kill / clean
# =============================================================================
kill:
	@killall qemu-system-riscv64 2>/dev/null || true
	@echo "✓ VMs encerradas"

clean:
	rm -f $(APP) $(APP_RISCV)
	rm -f $(INITRAMFS_OUT)
	rm -f kernel/so2_location.ko kernel/*.o kernel/*.mod kernel/*.mod.c
	rm -f kernel/modules.order kernel/Module.symvers
	rm -rf arquivos-qemu/tmp
	rm -rf $(LOGS_DIR) $(RESULTS_DIR)
	rm -f /tmp/initramfs_so2.cpio /tmp/initramfs_output_*.cpio
	@echo "✓ limpeza concluída"
	@echo "  PRESERVADOS: arquivos-qemu/Image e arquivos-qemu/initramfs.cpio"