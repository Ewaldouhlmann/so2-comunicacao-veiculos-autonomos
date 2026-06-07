CXX       := g++
CXX_RISCV := riscv64-linux-gnu-g++
CXXFLAGS  := -std=c++17 -Wall -Wextra -w -pthread \
             -Ilib/core -Ilib/network -Ilib/protocol -Ilib/time -Iapp
CXXFLAGS_RISCV := -std=c++17 -static -w -pthread \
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
NUM_VMS       ?= 24
NUM_MSGS      ?= 40
TEST_DURATION ?= 60
LOGS_DIR      := logs
KERNEL_KO     := kernel/so2_location.ko

.PHONY: all build build-riscv kernel pack test kill clean

all: build build-riscv kernel pack test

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

pack: build-riscv kernel
	@bash scripts/pack.sh "$(CURDIR)" "arquivos-qemu/tmp/rootfs" \
	    "$(APP_RISCV)" "$(INITRAMFS)" "$(INITRAMFS_OUT)" \
	    "test/communication/tests.csv" "latency" "$(NUM_MSGS)" "$(NUM_VMS)"

test: pack
	@echo ""
	@echo "=== Teste SO2 — $(NUM_VMS) VMs, $(NUM_MSGS) msgs ==="
	@mkdir -p $(LOGS_DIR)
	@for i in $$(seq 1 $(NUM_VMS)); do \
		mac=$$(printf "00:00:00:00:%02X:00" $$i); \
		qemu-system-riscv64 -m 128M -M virt -nographic \
			-kernel $(IMAGE) -initrd $(INITRAMFS_OUT) \
			--append "rdinit=/so2_start.sh" \
			-netdev socket,id=net0,mcast=$(MCAST) \
			-device virtio-net-device,netdev=net0,mac=$$mac \
			> $(LOGS_DIR)/vm$$i.log 2>&1 & \
	done
	@echo ">>> Rodando ($(TEST_DURATION)s)..."
	@sleep $(TEST_DURATION)
	@$(MAKE) kill
	@sleep 2
	@echo ""
	@echo "=== Resultados ==="
	@for i in $$(seq 1 $(NUM_VMS)); do \
		echo "--- VM$$i ---"; \
		grep -aE "KernelModule|QuadrantTest|SpatialSync|Latencia" \
			$(LOGS_DIR)/vm$$i.log 2>/dev/null | head -20 || echo "  sem dados"; \
	done
	@echo "✓ logs em $(LOGS_DIR)/"

kill:
	@killall qemu-system-riscv64 2>/dev/null || true
	@echo "✓ VMs encerradas"

clean:
	rm -f $(APP) $(APP_RISCV) $(INITRAMFS_OUT)
	rm -f kernel/so2_location.ko kernel/*.o kernel/*.mod kernel/*.mod.c
	rm -f kernel/modules.order kernel/Module.symvers
	rm -rf arquivos-qemu/tmp $(LOGS_DIR)
	rm -f /tmp/initramfs_so2.cpio
	@echo "✓ limpeza concluída"
