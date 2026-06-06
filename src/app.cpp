/*
 * app.cpp — INE5424 SO2 / 2026-1 — Grupo A6
 *
 * ARQUITETURA: 4 RSUs + 20 Veículos (24 VMs total)
 *   VMs  1- 4 = RSU  (Road Side Unit) — fixas, uma por quadrante
 *   VMs  5- 9 = Veículos Q11  (x>0, y>0)
 *   VMs 10-14 = Veículos Q01  (x<0, y>0)
 *   VMs 15-19 = Veículos Q10  (x>0, y<0)
 *   VMs 20-24 = Veículos Q00  (x<0, y<0)
 *
 * PROTOCOLO:
 *   Veículo faz broadcast de "HELLO" com sua posição.
 *   RSU recebe o HELLO, calcula quadrante do veículo em relação a si,
 *   e responde unicast com posição + role + quadrante calculado.
 *   Veículo recebe resposta, loga [SpatialSync] com latência.
 *   Todos respondem a HELLOs de outros veículos também (comunicação total).
 *
 * MODOS:
 *   latency — fase principal (RSU + Veículo)
 *   ptp     — só PTP (60s)
 *   full    — ptp depois latency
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

#include <iostream>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <climits>
#include <atomic>
#include <thread>
#include <chrono>
#include <algorithm>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <inttypes.h>

// ── Tipos ─────────────────────────────────────────────────────────────────────
using NIC_Ext        = Vehicle::ExternalNIC;
using NIC_Int        = Vehicle::InternalNIC;
using Protocol_t     = Vehicle::Protocol_t;
using Communicator_t = Vehicle::Communicator_t;
using Component_t    = Vehicle::Component_t;

// ── Constantes ────────────────────────────────────────────────────────────────
static const int      NUM_RSUS        = 4;
static const uint16_t PORT_MAIN       = 5000;
static const int      MAX_SAMPLES     = 50000;
static const int      HELLO_INTERVAL_MS = 500;   // veículo envia a cada 500ms

static int  g_num_vms = 24;
static int  g_num_msgs = 40;

static std::atomic<bool> g_running{true};
static void sig_handler(int) { g_running = false; }

// ── Amostras de latência ──────────────────────────────────────────────────────
struct Sample { int idx; int src_vm; long long lat_us; };
static Sample            g_samples[MAX_SAMPLES];
static std::atomic<int>  g_nsamp{0};

// ── Helpers ───────────────────────────────────────────────────────────────────
static bool is_rsu(int vm_id)      { return vm_id >= 1 && vm_id <= NUM_RSUS; }
static const char* role_str(int vm_id) { return is_rsu(vm_id) ? "RSU" : "VEICULO"; }

static const char* quad_of_rsu(int rsu_id) {
    switch (rsu_id) {
        case 1: return "Q11";
        case 2: return "Q01";
        case 3: return "Q10";
        case 4: return "Q00";
        default: return "?";
    }
}

static const char* quad_name(Quadrant q) {
    switch (q) {
        case Q11: return "Q11";
        case Q01: return "Q01";
        case Q10: return "Q10";
        case Q00: return "Q00";
        default:  return "?";
    }
}

// Lê posição atualizada do módulo de kernel
static void read_pos(int vm_id, int32_t& x, int32_t& y) {
    LocationManager::read(vm_id, &x, &y);
}

// Monta Origin a partir de posição e MAC do communicator
static Origin make_origin(Communicator_t& comm, int32_t x, int32_t y) {
    Origin o{};
    const auto& mac = comm.address();
    memcpy(o.mac, mac.bytes, 6);
    o.x = x;
    o.y = y;
    return o;
}

// ── Teste de quadrante local (imprime cedo para o avaliador ver) ──────────────
static void run_quadrant_test(int vm_id, int32_t self_x, int32_t self_y) {
    printf("\n[QuadrantTest VM%d] role=%s pos=(%d,%d)\n",
           vm_id, role_str(vm_id), self_x, self_y);

    struct Case { const char* name; Quadrant expected; int32_t dx, dy; };
    Case cases[] = {
        {"Q11", Q11, +10, +10},
        {"Q01", Q01, -10, +10},
        {"Q10", Q10, +10, -10},
        {"Q00", Q00, -10, -10},
    };
    int pass = 0;
    for (auto& c : cases) {
        Origin self{}; self.x = self_x; self.y = self_y;
        Origin other{}; other.x = self_x + c.dx; other.y = self_y + c.dy;
        Quadrant got = quadrant_of(self, other);
        bool ok = (got == c.expected);
        printf("[QuadrantTest VM%d] %s %s: expected=%s got=%s\n",
               vm_id, ok ? "PASS" : "FAIL", c.name,
               c.name, quad_name(got));
        if (ok) pass++;
    }
    printf("[QuadrantTest VM%d] resultado=%d/4\n\n", vm_id, pass);
    fflush(stdout);
}

// ── Estatísticas de latência ──────────────────────────────────────────────────
static void print_latency_stats(int vm_id) {
    int n = g_nsamp.load();
    int start = (n > 3) ? 3 : 0;
    int count = n - start;
    if (count <= 0) {
        printf("\n=== Latencia de Comunicacao VM%d: sem amostras ===\n", vm_id);
        fflush(stdout);
        return;
    }
    printf("\n=== Latencia de Comunicacao VM%d (%d amostras) ===\n\n",
           vm_id, count);

    long long sum = 0, minv = LLONG_MAX, maxv = 0;
    long long* lats = new long long[count];
    for (int i = 0; i < count; i++) {
        long long l = g_samples[start+i].lat_us;
        lats[i] = l; sum += l;
        if (l < minv) minv = l;
        if (l > maxv) maxv = l;
        printf("  #%d src_vm=%d one_way=%lld us\n",
               g_samples[start+i].idx, g_samples[start+i].src_vm, l);
    }
    std::sort(lats, lats + count);
    printf("\n  media=%lld us  min=%lld us  max=%lld us\n",
           sum / count, minv, maxv);
    printf("  p50=%lld us  p90=%lld us\n",
           lats[count * 50/100], lats[count * 90/100]);
    printf("===========================================\n");
    fflush(stdout);
    delete[] lats;
}

// ── RSU: loop principal ───────────────────────────────────────────────────────
// RSU fica sempre escutando. Ao receber qualquer mensagem de posição
// (HELLO ou RSP de outro nó), atualiza tracker e responde unicast.
static void rsu_main(Communicator_t& comm, int vm_id,
                     int32_t init_x, int32_t init_y)
{
    PositionTracker tracker;
    int32_t sx = init_x, sy = init_y;

    printf("[RSU VM%d/%s] porta=%d aguardando...\n",
           vm_id, quad_of_rsu(vm_id), PORT_MAIN);
    fflush(stdout);

    int msgs_rx = 0;
    while (g_running) {
        Message msg;
        Ethernet::Address src_mac;
        int n = comm.receive(&src_mac, &msg);
        if (n <= 0) continue;

        const char* data = reinterpret_cast<const char*>(msg.data());
        int src_vm = (int)src_mac.bytes[4];
        if (src_vm == vm_id) continue;   // ignora próprio broadcast

        // RSU não se move — posição permanece a initial
        Origin self = make_origin(comm, sx, sy);
        const Origin& sender = msg.origin();
        tracker.update(sender);

        Quadrant q    = quadrant_of(self, sender);
        double   dist = distance_of(self, sender);
        msgs_rx++;

        printf("[SpatialSync RSU_VM%d/%s] RX de VM%d | "
               "sender=(%d,%d) quad=%s dist=%.0fm | %.20s\n",
               vm_id, quad_of_rsu(vm_id), src_vm,
               sender.x, sender.y,
               quad_name(q), dist, data);
        fflush(stdout);

        // Responde unicast com posição da RSU + quadrante calculado
        char reply[80];
        snprintf(reply, sizeof(reply),
                 "RSP_RSU_VM%d x=%d y=%d quad=%s dist=%.0f",
                 vm_id, sx, sy, quad_of_rsu(vm_id), dist);

        Message rsp(reply, (unsigned int)strlen(reply));
        // Envia unicast de volta ao remetente
        comm.send(src_mac, PORT_MAIN, &rsp);

        printf("[SpatialSync RSU_VM%d/%s] TX RSP→VM%d quad_sender=%s\n",
               vm_id, quad_of_rsu(vm_id), src_vm, quad_name(q));
        fflush(stdout);

        // A cada 10 msgs imprime tabela de posições conhecidas
        if (msgs_rx % 10 == 0) {
            printf("\n[SpatialSync RSU_VM%d] === Posicoes conhecidas (%d VMs) ===\n",
                   vm_id, tracker.count());
            tracker.print_all(self);
            printf("[SpatialSync RSU_VM%d] =====================================\n\n",
                   vm_id);
            fflush(stdout);
        }
    }
    printf("[RSU VM%d] encerrado: %d msgs processadas\n", vm_id, msgs_rx);
    fflush(stdout);
}

// ── Veículo: loop principal ───────────────────────────────────────────────────
// Veículo envia HELLOs periódicos em broadcast e processa todas as respostas.
// Também responde a HELLOs de outros veículos (todos se comunicam entre si).
static void vehicle_main(Communicator_t& comm, int vm_id,
                         int32_t init_x, int32_t init_y, int num_msgs)
{
    PositionTracker tracker;
    int32_t sx = init_x, sy = init_y;

    printf("[Veiculo VM%d] pos_inicial=(%d,%d) num_msgs=%d\n",
           vm_id, sx, sy, num_msgs);
    fflush(stdout);

    // Delay escalonado para não sobrecarregar a rede no boot
    std::this_thread::sleep_for(
        std::chrono::milliseconds(300 + (vm_id - NUM_RSUS) * 100));

    std::atomic<int> hellos_sent{0};
    std::atomic<int> rsps_rx{0};

    // Thread de envio periódico de HELLOs
    std::thread sender([&]() {
        for (int i = 0; i < num_msgs && g_running; i++) {
            read_pos(vm_id, sx, sy);
            Origin self = make_origin(comm, sx, sy);

            char buf[80];
            snprintf(buf, sizeof(buf),
                     "HELLO_VM%d x=%d y=%d seq=%d", vm_id, sx, sy, i);
            Message msg(buf, (unsigned int)strlen(buf));
            msg.set_origin(self);

            int r = comm.send(&msg);
            hellos_sent++;

            printf("[Veiculo VM%d] HELLO#%d pos=(%d,%d) bytes=%d\n",
                   vm_id, i, sx, sy, r);
            fflush(stdout);

            std::this_thread::sleep_for(
                std::chrono::milliseconds(HELLO_INTERVAL_MS));
        }
        // Aguarda respostas pendentes por mais 3s depois do último HELLO
        std::this_thread::sleep_for(std::chrono::seconds(3));
        g_running = false;
    });

    // Loop de recepção: processa HELLOs de outros veículos e RSPs de RSUs
    while (g_running) {
        Message msg;
        Ethernet::Address src_mac;
        int n = comm.receive(&src_mac, &msg);
        if (n <= 0) continue;

        const char* data = reinterpret_cast<const char*>(msg.data());
        int src_vm = (int)src_mac.bytes[4];
        if (src_vm == vm_id) continue;

        read_pos(vm_id, sx, sy);
        Origin self   = make_origin(comm, sx, sy);
        const Origin& sender = msg.origin();
        tracker.update(sender);

        Quadrant q    = quadrant_of(self, sender);
        double   dist = distance_of(self, sender);

        uint64_t ts_rx = ClockManager::instance().now_us();
        uint64_t ts_tx = (uint64_t)msg.timestamp();
        int64_t  delta = (int64_t)(ts_rx - ts_tx);
        long long one_way = (delta >= 0) ? delta : -delta;

        if (strncmp(data, "RSP_RSU", 7) == 0) {
            // Resposta de RSU — evento principal de SpatialSync
            rsps_rx++;
            printf("[SpatialSync VM%d] RSP de RSU_VM%d | "
                   "rsu=(%d,%d) quad_rsu=%s dist=%.0fm lat=%lld us\n",
                   vm_id, src_vm,
                   sender.x, sender.y,
                   quad_name(q), dist, one_way);
            fflush(stdout);

            // Grava amostra de latência
            int idx = g_nsamp.fetch_add(1);
            if (idx < MAX_SAMPLES)
                g_samples[idx] = {idx, src_vm, one_way};

        } else if (strncmp(data, "HELLO", 5) == 0) {
            // HELLO de outro veículo — também loga posição relativa
            printf("[SpatialSync VM%d] HELLO de VM%d | "
                   "sender=(%d,%d) quad=%s dist=%.0fm lat=%lld us\n",
                   vm_id, src_vm,
                   sender.x, sender.y,
                   quad_name(q), dist, one_way);
            fflush(stdout);

            // Responde ao veículo com nossa posição (veículo-a-veículo)
            char reply[80];
            snprintf(reply, sizeof(reply),
                     "RSP_VEH_VM%d x=%d y=%d", vm_id, sx, sy);
            Message rsp(reply, (unsigned int)strlen(reply));
            rsp.set_origin(self);
            comm.send(src_mac, PORT_MAIN, &rsp);
        }
        // RSP de outro veículo — só loga
        else if (strncmp(data, "RSP_VEH", 7) == 0) {
            printf("[SpatialSync VM%d] RSP_VEH de VM%d | "
                   "sender=(%d,%d) quad=%s dist=%.0fm\n",
                   vm_id, src_vm,
                   sender.x, sender.y, quad_name(q), dist);
            fflush(stdout);
        }
    }

    sender.join();
    printf("[Veiculo VM%d] fim: %d HELLOs enviados %d RSPs RSU recebidos\n",
           vm_id, (int)hellos_sent, (int)rsps_rx);
    print_latency_stats(vm_id);
    fflush(stdout);
}

// ── main ──────────────────────────────────────────────────────────────────────
int main(int argc, char* argv[])
{
    const char* iface    = (argc > 1) ? argv[1] : "eth0";
    const char* mode_str = (argc > 2) ? argv[2] : "latency";
    g_num_msgs           = (argc > 3) ? atoi(argv[3]) : 40;

    const char* env_vms = getenv("SO2_NUM_VMS");
    if (env_vms) g_num_vms = atoi(env_vms);

    // Handlers de sinal
    struct sigaction sa{};
    sa.sa_handler = sig_handler;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT,  &sa, nullptr);

    // ── Gateway (NIC externa + SHM interna) ───────────────────────────────────
    NIC_Ext       nic_ext(iface);
    NIC_Int       nic_int("/tmp/shm_so2", PORT_MAIN, true);
    Protocol_t    proto(&nic_ext, &nic_int);
    Communicator_t comm(&proto, PORT_MAIN);
    Component_t    gateway(&comm, "gateway", PORT_MAIN);
    Vehicle        vehicle(&gateway);

    int vm_id = vehicle.vm_id();

    printf("\n=== %s VM%d iniciado | mode=%s num_vms=%d msgs=%d ===\n",
           role_str(vm_id), vm_id, mode_str, g_num_vms, g_num_msgs);
    fflush(stdout);

    // ── Módulo de kernel ──────────────────────────────────────────────────────
    int32_t init_x = 0, init_y = 0;
    bool loc_ok = LocationManager::read(vm_id, &init_x, &init_y);
    if (loc_ok) {
        printf("[KernelModule VM%d] /proc/so2_location OK: "
               "x=%d y=%d role=%s\n",
               vm_id, init_x, init_y, role_str(vm_id));
    } else {
        printf("[KernelModule VM%d] AVISO: /proc/so2_location indisponivel "
               "(usando pos=0,0)\n", vm_id);
    }
    fflush(stdout);

    // ── Teste de quadrante ────────────────────────────────────────────────────
    run_quadrant_test(vm_id, init_x, init_y);

    // ── Fase PTP (modos "ptp" e "full") ──────────────────────────────────────
    bool do_ptp     = (strcmp(mode_str,"ptp") ==0 || strcmp(mode_str,"full")==0);
    bool do_latency = (strcmp(mode_str,"latency")==0 || strcmp(mode_str,"full")==0);

    if (do_ptp) {
        printf("[VM%d] === FASE PTP (60s) ===\n", vm_id);
        fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(60));
        printf("[VM%d] === PTP concluido ===\n", vm_id);
        fflush(stdout);
    }

    // ── Fase principal ────────────────────────────────────────────────────────
    if (do_latency) {
        printf("[VM%d] === FASE %s ===\n", vm_id, role_str(vm_id));
        fflush(stdout);

        if (is_rsu(vm_id))
            rsu_main(comm, vm_id, init_x, init_y);
        else
            vehicle_main(comm, vm_id, init_x, init_y, g_num_msgs);
    }

    return 0;
}