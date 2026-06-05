/*
 * app.cpp — INE5424 Sistemas Operacionais II / 2026-1 — Grupo A6
 *
 * ARQUITETURA RSU + VEÍCULO:
 *   VMs 1-4 = RSU (Road Side Unit), uma por quadrante:
 *     VM1 = NE  (x=+200, y=+200)
 *     VM2 = NW  (x=-200, y=+200)
 *     VM3 = SE  (x=+200, y=-200)
 *     VM4 = SW  (x=-200, y=-200)
 *   VMs 5-9 = Veículos autônomos (1 por quadrante inicial + 1 extra)
 *
 * PROTOCOLO:
 *   Veículo envia broadcast "HELLO_VM%d x=%d y=%d" periodicamente.
 *   RSU que recebe responde "RSU_VM%d x=%d y=%d quad=%s" de volta.
 *   Veículo recebe resposta e loga quadrante/distância → SpatialSync.
 *
 * MODOS:
 *   latency  — RSU escuta + responde; Veículo envia + recebe; stats no fim
 *   ptp      — só executa sincronização PTP (60s) e sai
 *   full     — ptp DEPOIS latency (para avaliação completa)
 */

#include "vehicle.h"
#include "clock_manager.h"
#include "location_manager.h"
#include "nic_shm.h"
#include "nic_socket.h"
#include "protocol.h"
#include "communicator.h"
#include "message.h"
#include "position_tracker.h"
#include "spatial_utils.h"
#include <sched.h>
#include <sys/wait.h>
#include <inttypes.h>
#include <iostream>
#include <vector>
#include <climits>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <atomic>
#include <thread>
#include <chrono>
#include <unistd.h>
#include <signal.h>
#include <algorithm>

// ── Constantes ────────────────────────────────────────────────────────────────
static const int      MAX_SAMPLES   = 10000;
static int            NUM_VMS       = 24;
static const int      RSU_MAX_VM_ID = 4;   // VMs 1-4 são RSU; VMs 5-24 são Veículos

static const uint16_t PORT_GATEWAY    = 5000;
static const uint16_t PORT_SENSOR     = 5001;
static const uint16_t PORT_ECU        = 5002;
static const uint16_t PORT_PTP        = 5010;

using NIC_Ext        = Vehicle::ExternalNIC;
using NIC_Int        = Vehicle::InternalNIC;
using Protocol_t     = Vehicle::Protocol_t;
using Communicator_t = Vehicle::Communicator_t;
using Component_t    = Vehicle::Component_t;

static std::atomic<bool> g_running{true};
static void sig_handler(int) { g_running = false; }

// ── Amostras de latência ──────────────────────────────────────────────────────
struct Latency_Sample {
    int       index;
    int       src_vm;
    int       dst_vm;
    long long latency_us;
};
static Latency_Sample   g_latency_samples[MAX_SAMPLES];
static std::atomic<int> g_latency_sample_count{0};

// ── Helpers ───────────────────────────────────────────────────────────────────
static Ethernet::Address mac_of(int vm_id) {
    Ethernet::Address a = {};
    a.bytes[0] = 0x02;
    a.bytes[4] = (uint8_t)vm_id;
    a.bytes[5] = 0;
    return a;
}

static bool is_rsu(int vm_id) {
    return vm_id >= 1 && vm_id <= RSU_MAX_VM_ID;
}

static const char* quadrant_short_name(Quadrant q) {
    switch (q) {
        case Q11: return "Q11";
        case Q01: return "Q01";
        case Q10: return "Q10";
        case Q00: return "Q00";
        default:  return "?";
    }
}

// Quadrante fixo de cada RSU (baseado nas posições iniciais do kernel module)
static const char* rsu_quadrant_name(int rsu_vm_id) {
    switch (rsu_vm_id) {
        case 1: return "Q11";
        case 2: return "Q01";
        case 3: return "Q10";
        case 4: return "Q00";
        default: return "?";
    }
}

// ── Teste de quadrante local ──────────────────────────────────────────────────
static void run_quadrant_test(const Origin& self, int vm_id) {
    printf("\n[QuadrantTest VM%d] pos propria: x=%d y=%d\n",
           vm_id, self.x, self.y);
    fflush(stdout);

    struct Case {
        const char* label;
        Quadrant    expected;
        int32_t     dx, dy;
    } cases[] = {
        {"Q11", Q11,  10,  10},
        {"Q01", Q01, -10,  10},
        {"Q10", Q10,  10, -10},
        {"Q00", Q00, -10, -10},
    };
    int pass = 0;
    for (const auto& c : cases) {
        Origin other = self;
        other.x += c.dx;
        other.y += c.dy;
        Quadrant got = quadrant_of(self, other);
        bool ok = (got == c.expected);
        printf("[QuadrantTest VM%d] %s %s: expected=%s got=%s\n",
               vm_id, ok ? "PASS" : "FAIL", c.label,
               c.label, quadrant_short_name(got));
        if (ok) pass++;
    }
    printf("[QuadrantTest VM%d] %d/4 PASS\n\n", vm_id, pass);
    fflush(stdout);
}

// ── Estatísticas de latência ──────────────────────────────────────────────────
static void print_latency_stats(int vm_id) {
    int n = g_latency_sample_count.load();
    // Descarta as 3 primeiras amostras (warm-up)
    int start = (n > 3) ? 3 : 0;
    int count = n - start;
    if (count <= 0) {
        printf("\n=== Latencia de Comunicacao - VM%d: sem amostras ===\n", vm_id);
        fflush(stdout);
        return;
    }
    printf("\n=== Latencia de Comunicacao - VM%d (%d amostras) ===\n\n",
           vm_id, count);
    long long sum = 0, min_lat = LLONG_MAX, max_lat = 0;
    long long* lats = new long long[count];
    for (int i = 0; i < count; i++) {
        long long l = g_latency_samples[start + i].latency_us;
        lats[i] = l;
        sum += l;
        if (l < min_lat) min_lat = l;
        if (l > max_lat) max_lat = l;
        printf("  Amostra #%d: src_vm=%d dst_vm=%d one_way=%lld us\n",
               g_latency_samples[start + i].index,
               g_latency_samples[start + i].src_vm,
               g_latency_samples[start + i].dst_vm, l);
    }
    std::sort(lats, lats + count);
    long long avg = sum / count;
    printf("\n  media: %lld us  min: %lld us  max: %lld us\n", avg, min_lat, max_lat);
    printf("  p50:   %lld us\n", lats[count * 50 / 100]);
    printf("  p90:   %lld us\n", lats[count * 90 / 100]);
    printf("==============================\n");
    fflush(stdout);
    delete[] lats;
}

// ── RSU: recebe HELLOs e responde com posição própria ─────────────────────────
static void rsu_loop(Communicator_t* comm, int rsu_vm_id,
                     int32_t self_x, int32_t self_y) {
    PositionTracker tracker;
    printf("[RSU VM%d/%s] escutando na porta %d...\n",
           rsu_vm_id, rsu_quadrant_name(rsu_vm_id), PORT_SENSOR);
    fflush(stdout);

    int msgs_received = 0;

    while (g_running) {
        Message msg;
        Ethernet::Address src_mac;
        int n = comm->receive(&src_mac, &msg);
        if (n <= 0) continue;

        const char* data = reinterpret_cast<const char*>(msg.data());
        int src_vm = (int)src_mac.bytes[4];

        // Só processa HELLOs de veículos
        if (n < 5 || strncmp(data, "HELLO", 5) != 0) continue;

        msgs_received++;
        const Origin& sender = msg.origin();
        tracker.update(sender);

        // Lê posição atual do módulo de kernel
        int32_t cur_x = self_x, cur_y = self_y;
        LocationManager::read(rsu_vm_id, &cur_x, &cur_y);

        Origin self_orig{};
        memcpy(self_orig.mac, comm->address().bytes, 6);
        self_orig.x = cur_x;
        self_orig.y = cur_y;

        Quadrant q   = quadrant_of(self_orig, sender);
        double   dist = distance_of(self_orig, sender);

        printf("[SpatialSync RSU_VM%d/%s] RX HELLO de VM%d | "
               "sender=(%d,%d) | quadrante=%s dist=%.0fm\n",
               rsu_vm_id, rsu_quadrant_name(rsu_vm_id), src_vm,
               sender.x, sender.y, quadrant_short_name(q), dist);
        fflush(stdout);

        // Responde ao veículo com a posição da RSU
        char reply[64];
        snprintf(reply, sizeof(reply), "RSU_VM%d x=%d y=%d quad=%s",
                 rsu_vm_id, cur_x, cur_y, rsu_quadrant_name(rsu_vm_id));
        Message resp(reply, (unsigned int)strlen(reply));
        resp.set_timestamp();

        // Broadcast para que todos os veículos recebam
        comm->send(&resp);

        printf("[SpatialSync RSU_VM%d/%s] TX resposta: %s\n",
               rsu_vm_id, rsu_quadrant_name(rsu_vm_id), reply);
        fflush(stdout);

        // A cada 5 mensagens imprime sumário de posições conhecidas
        if (msgs_received % 5 == 0) {
            printf("\n[SpatialSync RSU_VM%d] === Posicoes conhecidas ===\n",
                   rsu_vm_id);
            tracker.print_all(self_orig);
            printf("[SpatialSync RSU_VM%d] ===========================\n\n",
                   rsu_vm_id);
            fflush(stdout);
        }
    }

    printf("[RSU VM%d] %d HELLOs processados\n", rsu_vm_id, msgs_received);
    fflush(stdout);
}

// ── Veículo: envia HELLOs e processa respostas das RSUs ──────────────────────
static void vehicle_loop(Communicator_t* comm, int vm_id,
                         int32_t self_x, int32_t self_y, int num_msgs) {
    PositionTracker tracker;
    printf("[Veiculo VM%d] iniciando: pos=(%d,%d) num_msgs=%d\n",
           vm_id, self_x, self_y, num_msgs);
    fflush(stdout);

    // Pequeno delay escalonado para não enviar todos ao mesmo tempo
    std::this_thread::sleep_for(std::chrono::milliseconds(500 + vm_id * 200));

    int hellos_sent = 0;
    int respostas   = 0;

    // Thread de envio de HELLOs periódicos
    std::thread sender([&]() {
        for (int i = 0; i < num_msgs && g_running; i++) {
            // Lê posição atualizada do módulo a cada envio
            int32_t cx = self_x, cy = self_y;
            LocationManager::read(vm_id, &cx, &cy);

            char buf[64];
            snprintf(buf, sizeof(buf), "HELLO_VM%d x=%d y=%d seq=%d",
                     vm_id, cx, cy, i);
            Message msg(buf, (unsigned int)strlen(buf));
            msg.set_timestamp();

            int r = comm->send(&msg);
            hellos_sent++;
            printf("[Veiculo VM%d] HELLO#%d pos=(%d,%d) result=%d\n",
                   vm_id, i, cx, cy, r);
            fflush(stdout);

            std::this_thread::sleep_for(std::chrono::milliseconds(800));
        }
        std::this_thread::sleep_for(std::chrono::seconds(3));
        g_running = false;
    });

    // Recebe respostas das RSUs
    while (g_running) {
        Message msg;
        Ethernet::Address src_mac;
        int n = comm->receive(&src_mac, &msg);
        if (n <= 0) continue;

        const char* data = reinterpret_cast<const char*>(msg.data());
        int src_vm = (int)src_mac.bytes[4];

        // Só processa respostas RSU
        if (n < 3 || strncmp(data, "RSU", 3) != 0) continue;

        respostas++;
        const Origin& sender = msg.origin();
        tracker.update(sender);

        // Lê posição própria atualizada
        int32_t cx = self_x, cy = self_y;
        LocationManager::read(vm_id, &cx, &cy);

        Origin self_orig{};
        memcpy(self_orig.mac, comm->address().bytes, 6);
        self_orig.x = cx;
        self_orig.y = cy;

        Quadrant q    = quadrant_of(self_orig, sender);
        double   dist = distance_of(self_orig, sender);

        uint64_t ts_rx = ClockManager::instance().now_us();
        uint64_t ts_tx = (uint64_t)msg.timestamp();
        int64_t  delta = (int64_t)ts_rx - (int64_t)ts_tx;
        int64_t  one_way = (delta >= 0) ? delta : -delta;

        printf("[SpatialSync VM%d] RSP de RSU_VM%d | "
               "rsu=(%d,%d) quad=%s dist=%.0fm latencia=%lld us | %s\n",
               vm_id, src_vm,
               sender.x, sender.y,
               quadrant_short_name(q), dist, one_way,
               reinterpret_cast<const char*>(msg.data()));
        fflush(stdout);

        // Grava amostra de latência
        int idx = g_latency_sample_count.fetch_add(1);
        if (idx < MAX_SAMPLES)
            g_latency_samples[idx] = {idx, src_vm, vm_id, one_way};
    }

    sender.join();
    printf("[Veiculo VM%d] fim: %d HELLOs enviados, %d respostas recebidas\n",
           vm_id, hellos_sent, respostas);
    fflush(stdout);
}

// ── Processo filho (componente interno via SHM) ───────────────────────────────
static void run_child_component(const std::string& name, uint16_t port,
                                int vm_id, int num_msgs,
                                int32_t self_x, int32_t self_y) {
    NIC_Shm<Engine_Shm> nic_int("/tmp/shm_so2", port, false);
    Protocol_t proto(nullptr, &nic_int);
    Communicator<Protocol_t> comm(&proto, port);
    Component_t comp(&comm, name, port);

    printf("  [Filho %s] pronto em VM%d\n", name.c_str(), vm_id);
    fflush(stdout);

    if (is_rsu(vm_id)) {
        rsu_loop(&comm, vm_id, self_x, self_y);
    } else {
        vehicle_loop(&comm, vm_id, self_x, self_y, num_msgs);
        print_latency_stats(vm_id);
    }
    exit(0);
}

// ── main ──────────────────────────────────────────────────────────────────────
int main(int argc, char* argv[]) {
    const char* iface    = (argc > 1) ? argv[1] : "eth0";
    const char* mode_str = (argc > 2) ? argv[2] : "latency";
    int num_msgs         = (argc > 3) ? atoi(argv[3]) : 20;

    const char* env_num_vms = getenv("SO2_NUM_VMS");
    if (env_num_vms) NUM_VMS = atoi(env_num_vms);

    printf("[App] NUM_VMS=%d mode=%s iface=%s\n", NUM_VMS, mode_str, iface);
    fflush(stdout);

    struct sigaction sa{};
    sa.sa_handler = sig_handler;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT,  &sa, nullptr);

    // ── Gateway (processo principal da VM) ────────────────────────────────────
    NIC_Socket<Engine_Socket>  nic_ext(iface);
    NIC_Shm<Engine_Shm>        nic_int("/tmp/shm_so2", PORT_GATEWAY, true);
    Protocol_t proto_gw(&nic_ext, &nic_int);
    Communicator<Protocol_t>   comm_gw(&proto_gw, PORT_GATEWAY);
    Component_t gateway(&comm_gw, "gateway", PORT_GATEWAY);
    Vehicle vehicle(&gateway);
    int vm_id = vehicle.vm_id();

    printf("=== %s VM%d iniciado (PID=%d) ===\n",
           is_rsu(vm_id) ? "RSU" : "Veiculo",
           vm_id, getpid());
    fflush(stdout);

    // ── Módulo de kernel ──────────────────────────────────────────────────────
    int32_t init_x = 0, init_y = 0;
    bool loc_ok = LocationManager::read(vm_id, &init_x, &init_y);
    if (loc_ok) {
        printf("[KernelModule VM%d] /proc/so2_location OK: x=%d y=%d role=%s\n",
               vm_id, init_x, init_y,
               is_rsu(vm_id) ? rsu_quadrant_name(vm_id) : "veiculo");
    } else {
        printf("[KernelModule VM%d] AVISO: /proc/so2_location indisponivel\n", vm_id);
    }
    fflush(stdout);

    // ── Teste de quadrante local ──────────────────────────────────────────────
    Origin self_origin{};
    memcpy(self_origin.mac, gateway.local_mac().bytes, 6);
    self_origin.x = init_x;
    self_origin.y = init_y;
    run_quadrant_test(self_origin, vm_id);

    // ── Fase PTP (apenas modos "ptp" e "full") ────────────────────────────────
    bool do_ptp     = (strcmp(mode_str, "ptp")  == 0 ||
                       strcmp(mode_str, "full") == 0);
    bool do_latency = (strcmp(mode_str, "latency") == 0 ||
                       strcmp(mode_str, "full")    == 0);

    if (do_ptp) {
        printf("\n[VM%d] === FASE PTP (60s) ===\n", vm_id);
        fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(60));
        printf("[VM%d] === FASE PTP concluida ===\n", vm_id);
        fflush(stdout);
    }

    // ── Fase principal: RSU ou Veículo ────────────────────────────────────────
    if (do_latency) {
        printf("\n[VM%d] === FASE %s (%d msgs) ===\n",
               vm_id, is_rsu(vm_id) ? "RSU" : "VEICULO", num_msgs);
        fflush(stdout);

        // Cria processo filho com porta PORT_SENSOR para comunicação
        pid_t child = fork();
        if (child == 0) {
            run_child_component(
                is_rsu(vm_id) ? "rsu" : "veiculo",
                PORT_SENSOR, vm_id, num_msgs, init_x, init_y
            );
            // run_child_component chama exit() — não retorna
        }

        // Processo pai aguarda filho
        while (g_running) {
            int status;
            pid_t p = waitpid(child, &status, WNOHANG);
            if (p > 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        kill(child, SIGTERM);
        waitpid(child, nullptr, 0);

        printf("[VM%d] === FASE %s concluida ===\n",
               vm_id, is_rsu(vm_id) ? "RSU" : "VEICULO");
        fflush(stdout);
    }

    return 0;
}