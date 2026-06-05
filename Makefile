CXX            := g++
CXX_RISCV      := riscv64-linux-gnu-g++
CXXFLAGS       := -std=c++17 -Wall -Wextra -Iinclude -pthread -w
CXXFLAGS_RISCV := -std=c++17 -static -pthread -Iinclude -w

SRC_DIR  := src
OBJ_DIR  := build

LIB_SRCS := $(SRC_DIR)/ethernet.cpp \
             $(SRC_DIR)/engine_shm.cpp   \
             $(SRC_DIR)/engine_socket.cpp   \
             $(SRC_DIR)/message.cpp \
			 $(SRC_DIR)/clock_manager.cpp \
			 $(SRC_DIR)/location_manager.cpp
LIB_OBJS := $(patsubst $(SRC_DIR)/%.cpp, $(OBJ_DIR)/%.o, $(LIB_SRCS))
LIB      := libso2.a
APP      := app
APP_SRC  := $(SRC_DIR)/app.cpp
ALL_SRCS := $(wildcard $(SRC_DIR)/*.cpp)
APP_RISCV_SRCS := $(filter-out $(SRC_DIR)/location_provider.cpp, $(ALL_SRCS))

APP_RISCV    := app_riscv
QEMU_DIR     := arquivos-qemu
INITRAMFS    := $(QEMU_DIR)/initramfs.cpio
INITRAMFS_CU := $(QEMU_DIR)/initramfs_custom.cpio
INITRAMFS_PTP := $(QEMU_DIR)/initramfs_ptp.cpio
INITRAMFS_LAT  := $(QEMU_DIR)/initramfs_lat.cpio
INITRAMFS_FULL := $(QEMU_DIR)/initramfs_full.cpio
IMAGE        := $(QEMU_DIR)/Image
ROOTFS_DIR   := $(QEMU_DIR)/tmp/rootfs_so2
TESTS_CONFIG_DIR := test/communication/tests.csv
MCAST        := 230.0.0.1:1234
NUM_VMS      ?= 24
NUM_MSGS     ?= 100
TEST_DURATION?= 60
LOGS_DIR     := logs
ROOTFS_ABS := $(subst $(SPACE),\ ,$(CURDIR)/$(ROOTFS_DIR))
SPACE := $(empty) $(empty)

# ── módulo de kernel ──────────────────────────────────────────────────────────
KERNEL_MODULE_DIR := src/kernel_module
KERNEL_MODULE_KO  := $(KERNEL_MODULE_DIR)/so2_location.ko

.PHONY: all build build-riscv kernel-module pack test kill stop clean \
        test-unit test-timestamp test-full pack-full _print-full \
        pack-ptp pack-latency test-ptp test-latency kernel-module-clean

all: build build-riscv kernel-module pack-full test-full

test: test-full

# ── compilar x86 ──────────────────────────────────────────────────────────────
$(OBJ_DIR)/%.o: $(SRC_DIR)/%.cpp
	@mkdir -p $(OBJ_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJS)
	ar rcs $@ $^

build: $(LIB)
	$(CXX) $(CXXFLAGS) $(APP_SRC) -L. -lso2 -o $(APP)
	@echo "✓ $(APP) compilado (x86)"

# ── compilar RISC-V ───────────────────────────────────────────────────────────
build-riscv:
	$(CXX_RISCV) $(CXXFLAGS_RISCV) $(APP_RISCV_SRCS) -o $(APP_RISCV)
	@echo "✓ $(APP_RISCV) compilado (RISC-V)"
	@file $(APP_RISCV)

# ── compilar módulo de kernel (automático) ────────────────────────────────────
# Invoca scripts/build_kernel_module.sh que:
#   1. Verifica se riscv64-linux-gnu-gcc está instalado
#   2. Baixa os headers do kernel Alpine RISC-V via wget (uma única vez)
#   3. Compila so2_location.c com cross-compiler
#   4. Deixa so2_location.ko em src/kernel_module/
#
# Se o .ko já existir, o script retorna imediatamente sem fazer nada.
kernel-module: $(KERNEL_MODULE_KO)

$(KERNEL_MODULE_KO): $(KERNEL_MODULE_DIR)/so2_location.c $(KERNEL_MODULE_DIR)/Makefile
	@bash scripts/build_kernel_module.sh "$(CURDIR)"

kernel-module-clean:
	@rm -f $(KERNEL_MODULE_KO) $(KERNEL_MODULE_DIR)/*.o \
	       $(KERNEL_MODULE_DIR)/*.mod $(KERNEL_MODULE_DIR)/*.mod.c \
	       $(KERNEL_MODULE_DIR)/modules.order $(KERNEL_MODULE_DIR)/Module.symvers
	@rm -f arquivos-qemu/linux-6.15.5/.modules_prepared \
	       arquivos-qemu/linux-6.15.5/.config \
	       arquivos-qemu/linux-6.15.5/include/generated/autoconf.h \
	       arquivos-qemu/linux-6.15.5/include/config/auto.conf
	@echo "✓ módulo de kernel limpo"

# ── pack PTP ──────────────────────────────────────────────────────────────────
pack-ptp: build-riscv
	@bash scripts/pack.sh "$(CURDIR)" "$(ROOTFS_DIR)" "$(APP_RISCV)" \
	    "$(INITRAMFS)" "$(INITRAMFS_PTP)" "$(TESTS_CONFIG_DIR)" \
	    "ptp" "0"
	@rm -f /tmp/initramfs_so2.cpio /tmp/initramfs_output_*.cpio

# ── pack Latency ──────────────────────────────────────────────────────────────
pack-latency: build-riscv
	@bash scripts/pack.sh "$(CURDIR)" "$(ROOTFS_DIR)" "$(APP_RISCV)" \
	    "$(INITRAMFS)" "$(INITRAMFS_LAT)" "$(TESTS_CONFIG_DIR)" \
	    "latency" "$(NUM_MSGS)"

# ── pack Full ─────────────────────────────────────────────────────────────────
pack-full: build-riscv kernel-module
	@bash scripts/pack.sh "$(CURDIR)" "$(ROOTFS_DIR)" "$(APP_RISCV)" \
	    "$(INITRAMFS)" "$(INITRAMFS_FULL)" "$(TESTS_CONFIG_DIR)" \
	    "latency" "$(NUM_MSGS)" "$(NUM_VMS)"

# ── test PTP ──────────────────────────────────────────────────────────────────
test-ptp: pack-ptp
	@echo ""
	@echo "========================================="
	@echo "  TEST PTP — $(NUM_VMS) VMs"
	@echo "========================================="
	@mkdir -p $(LOGS_DIR)
	@for i in $$(seq 1 $(NUM_VMS)); do \
		mac=$$(printf "00:00:00:00:%02X:00" $$i); \
		stdbuf -oL -eL qemu-system-riscv64 -m 128M -M virt -nographic \
			-kernel $(IMAGE) \
			-initrd $(INITRAMFS_PTP) \
			--append "rdinit=/so2_start.sh" \
			-netdev socket,id=net0,mcast=$(MCAST) \
			-device virtio-net-device,netdev=net0,mac=$$mac \
			> $(LOGS_DIR)/ptp_vm$$i.log 2>&1 & \
	done
	@echo ">>> Correndo test PTP ($(TEST_DURATION)s)..."
	@sleep 60
	@$(MAKE) kill
	@sleep 2
	@$(MAKE) _print-ptp

# ── test latencia ─────────────────────────────────────────────────────────────
test-latency: pack-latency
	@echo ""
	@echo "========================================="
	@echo "  TEST LATENCIA — $(NUM_VMS) VMs, $(NUM_MSGS) msgs"
	@echo "========================================="
	@mkdir -p $(LOGS_DIR)
	@for i in $$(seq 1 $(NUM_VMS)); do \
		mac=$$(printf "00:00:00:00:%02X:00" $$i); \
		echo "  VM$$i MAC=$$mac"; \
		stdbuf -oL -eL qemu-system-riscv64 -m 128M -M virt -nographic \
			-kernel $(IMAGE) \
			-initrd $(INITRAMFS_LAT) \
			--append "rdinit=/so2_start.sh" \
			-netdev socket,id=net0,mcast=$(MCAST) \
			-device virtio-net-device,netdev=net0,mac=$$mac \
			> $(LOGS_DIR)/vm$$i.log 2>&1 & \
	done
	@echo ">>> Correndo test de latencia ($(TEST_DURATION)s)..."
	@sleep 60
	@make kill
	@sleep 2
	@make _print-latency

# ── print resultados PTP ──────────────────────────────────────────────────────
_print-ptp:
	@echo ""
	@echo "=== Resultados PTP ==="
	@for i in $$(seq 1 $(NUM_VMS)); do \
		echo ""; \
		echo "--- VM$$i ---"; \
		if [ -f $(LOGS_DIR)/ptp_vm$$i.log ]; then \
			grep -aE '\[PTPSlave\] Cycle=|\[PTPSlave\] CLOCK SYNCHRONIZED' \
				$(LOGS_DIR)/ptp_vm$$i.log || echo "  sem dados"; \
		else \
			echo "  log não encontrado"; \
		fi; \
	done
	@echo ""

# ── test-full ─────────────────────────────────────────────────────────────────
test-full: pack-full
	@echo ""
	@echo "========================================="
	@echo "  TEST FULL — $(NUM_VMS) VMs (todas enviam e recebem)"
	@echo "========================================="
	@mkdir -p $(LOGS_DIR)
	@for i in $$(seq 1 $(NUM_VMS)); do \
		mac=$$(printf "00:00:00:00:%02X:00" $$i); \
		echo "  Iniciando VM$$i MAC=$$mac"; \
		stdbuf -oL -eL qemu-system-riscv64 -m 128M -M virt -nographic \
			-kernel $(IMAGE) \
			-initrd $(INITRAMFS_FULL) \
			--append "rdinit=/so2_start.sh" \
			-netdev socket,id=net0,mcast=$(MCAST) \
			-device virtio-net-device,netdev=net0,mac=$$mac \
			> $(LOGS_DIR)/full_vm$$i.log 2>&1 & \
	done
	@echo ">>> VMs iniciadas. Aguardando mensagens... ($(TEST_DURATION)s)"
	@sleep 60
	@$(MAKE) kill
	@sleep 2
	@$(MAKE) _print-full

# ── print resultados full ─────────────────────────────────────────────────────
_print-full:
	@echo ""
	@echo "=== Resultados P4 — Sincronizacao Espacial ==="
	@for i in $$(seq 1 $(NUM_VMS)); do \
		echo ""; \
		echo "--- VM$$i ---"; \
		if [ -f $(LOGS_DIR)/full_vm$$i.log ]; then \
			grep -aE "KernelModule|QuadrantTest|SpatialSync|Latencia de|RSU VM|Veiculo VM|HELLO|RSP de RSU" \
				$(LOGS_DIR)/full_vm$$i.log | head -30 || echo "  sem dados"; \
		else \
			echo "  log nao encontrado"; \
		fi; \
	done
	@echo ""
	@echo "✓ logs completos em $(LOGS_DIR)/full_vm*.log"

# ── print resultados latencia ─────────────────────────────────────────────────
_print-latency:
	@echo ""
	@echo "=== Resultados ==="
	@for i in $$(seq 1 $(NUM_VMS)); do \
		echo "--- VM$$i ---"; \
		if [ -f $(LOGS_DIR)/vm$$i.log ]; then \
			sed -n '/Latencia de Comunicação/,/==============/p' $(LOGS_DIR)/vm$$i.log || echo "  sem dados"; \
		else \
			echo "  log não encontrado"; \
		fi; \
	done
	@echo ""
	@echo "✓ logs em $(LOGS_DIR)/"

# ── unit tests ────────────────────────────────────────────────────────────────
TEST_UNIQUENESS := test_timestamp_uniqueness
test-timestamp: $(LIB)
	$(CXX) $(CXXFLAGS) -DUSE_GTEST \
	    test/test_timestamp_uniqueness.cpp -L. -lso2 -lgtest -lgtest_main -pthread -o $(TEST_UNIQUENESS)
	@echo "✓ $(TEST_UNIQUENESS) compilado"
	@./$(TEST_UNIQUENESS) --gtest_print_time=1 --gtest_color=yes

test-unit: test-timestamp
	@echo "✓ Todos os testes unitários completados"

# ── utilities ─────────────────────────────────────────────────────────────────
kill:
	@killall qemu-system-riscv64 2>/dev/null || true
	@echo "✓ VMs encerradas"

stop: kill
	@tmux kill-session -t so2 2>/dev/null || true
	@echo "✓ sessão tmux encerrada"

clean:
	rm -rf $(OBJ_DIR)
	rm -f  $(LIB) $(APP) $(APP_RISCV) $(APP_LOCAL)
	rm -f  $(INITRAMFS_CU) $(INITRAMFS_PTP) $(INITRAMFS_LAT) $(INITRAMFS_FULL)
	rm -f  /tmp/initramfs_so2.cpio /tmp/initramfs_output_*.cpio
	rm -rf $(ROOTFS_DIR)
	rm -rf $(LOGS_DIR)
	rm -f  test_position test_timestamp_uniqueness
	$(MAKE) kernel-module-clean
	@echo "✓ limpeza concluída"

# ── build local (sem root) ────────────────────────────────────────────────────
APP_LOCAL := app_local
build-local:
	$(CXX) $(CXXFLAGS) -DUSE_UDP_ENGINE \
	    src/ethernet.cpp src/engine_udp.cpp src/message.cpp \
	    src/app.cpp -L. -o $(APP_LOCAL)
	@echo "✓ $(APP_LOCAL) compilado (sem root)"

# ── test-position ─────────────────────────────────────────────────────────────
TEST_POSITION := test_position
test-position:
	$(CXX) $(CXXFLAGS) \
	    test/test_position.cpp \
	    src/ethernet.cpp \
	    src/clock_manager.cpp \
	    src/message.cpp \
	    src/location_manager.cpp \
	    -o $(TEST_POSITION)
	@echo "✓ $(TEST_POSITION) compilado"
	@./$(TEST_POSITION)