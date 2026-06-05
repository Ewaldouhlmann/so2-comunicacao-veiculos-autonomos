#!/bin/bash
# executa 5 VMs em painéis tmux separados

QEMU_DIR="arquivos-qemu"
IMAGE="$QEMU_DIR/Image"
INITRAMFS="$QEMU_DIR/initramfs_custom.cpio"
MCAST="230.0.0.1:1234"
NUM_VMS=${1:-5}

# fechar sessão tmux anterior, se existir
tmux kill-session -t so2 2>/dev/null || true

# criar nova sessão tmux
tmux new-session -d -s so2 -x 220 -y 50

for i in $(seq 1 $NUM_VMS); do
    mac=$(printf "00:00:00:00:00:%02X" $i)
    
    if [ $i -eq 1 ]; then
        # primeiro painel já existe
        tmux send-keys -t so2:0 "qemu-system-riscv64 -m 128M -M virt -nographic \
            -kernel $IMAGE \
            -initrd $INITRAMFS \
            --append 'root=/dev/ram' \
            -netdev socket,id=net0,mcast=$MCAST \
            -device virtio-net-device,netdev=net0,mac=$mac" Enter
    else
        # criar novo painel
        tmux split-window -t so2 -h
        tmux send-keys -t so2 "qemu-system-riscv64 -m 128M -M virt -nographic \
            -kernel $IMAGE \
            -initrd $INITRAMFS \
            --append 'root=/dev/ram' \
            -netdev socket,id=net0,mcast=$MCAST \
            -device virtio-net-device,netdev=net0,mac=$mac" Enter
    fi
    
    sleep 1
done

# organizar painéis em grade
tmux select-layout -t so2 tiled

# abrir sessão
tmux attach -t so2