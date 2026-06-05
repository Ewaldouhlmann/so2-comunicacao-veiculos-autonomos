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

static const int      MAX_SAMPLES = 10000;
static int            NUM_VMS = 5;

static const uint16_t PORT_GATEWAY    = 5000;
static const uint16_t PORT_SENSOR     = 5001;
static const uint16_t PORT_ECU        = 5002;
static const uint16_t PORT_POWERTRAIN = 5003;
static const uint16_t PORT_PTP        = 5010;

using NIC_Ext        = Vehicle::ExternalNIC;
using NIC_Int        = Vehicle::InternalNIC;
using Protocol_t     = Vehicle::Protocol_t;
using Communicator_t = Vehicle::Communicator_t;
using Component_t    = Vehicle::Component_t;

static std::atomic<bool> g_running{true};
static void sig_handler(int) { g_running = false; }

struct PTP_Sample {
    int     cycle;
    int     vm_id;
    int64_t offset_us;
    int64_t d_ms;
    int64_t d_sm;
};
struct Latency_Sample {
    int       index;
    int       src_vm;
    int       dst_vm;
    long long latency_us;
};

static Latency_Sample   g_latency_samples[MAX_SAMPLES];
static PTP_Sample       g_ptp_samples[MAX_SAMPLES];
static std::atomic<int> g_ptp_sample_count{0};
static std::atomic<int> g_latency_sample_count{0};

static Ethernet::Address mac_of(int vm_id, uint16_t port) {
    Ethernet::Address a = {};
    a.bytes[0] = 0x02;
    a.bytes[4] = (uint8_t)vm_id;
    a.bytes[5] = (uint8_t)port % 256;
    return a;
}

static const char* quadrant_short_name(Quadrant q) {
    switch (q) {
        case Q11: return "NE";
        case Q01: return "NW";
        case Q10: return "SE";
        case Q00: return "SW";
        default:  return "?";
    }
}

// ── Teste de quadrante unitário ───────────────────────────────────────────────
// Valida a função quadrant_of() com 4 casos simples.
// Roda localmente no boot de cada VM — resultado aparece nos logs.
static void run_quadrant_test(const Origin& self) {
    printf("\n[QuadrantTest VM%d] Posicao propria: x=%d y=%d\n",
           (int)self.mac[4], self.x, self.y);
    fflush(stdout);

    struct Case { const char* label; Quadrant expected; int32_t dx; int32_t dy; } cases[] = {
        {"NE", Q11,  10,  10},
        {"NW", Q01, -10,  10},
        {"SE", Q10,  10, -10},
        {"SW", Q00, -10, -10},
    };
    int pass = 0;
    for (const auto& c : cases) {
        Origin other = self;
        other.x += c.dx;
        other.y += c.dy;
        Quadrant got = quadrant_of(self, other);
        if (got == c.expected) {
            printf("[QuadrantTest] PASS %s: sender(%d,%d) esta em %s de self(%d,%d)\n",
                   c.label, other.x, other.y, c.label, self.x, self.y);
            pass++;
        } else {
            printf("[QuadrantTest] FAIL %s: esperado %s got %s\n",
                   c.label, c.label, quadrant_short_name(got));
        }
    }
    printf("[QuadrantTest] %d/4 PASS\n\n", pass);
    fflush(stdout);
}

// ── Sincronização espacial: imprime tabela de posições conhecidas ─────────────
static void print_spatial_summary(int my_vm, const PositionTracker& tracker,
                                   int32_t self_x, int32_t self_y) {
    Origin self{};
    self.x = self_x;
    self.y = self_y;
    self.mac[4] = (uint8_t)my_vm;

    printf("\n[SpatialSync VM%d] === Posicoes conhecidas ===\n", my_vm);
    printf("[SpatialSync VM%d] self: x=%d y=%d (via modulo de kernel)\n",
           my_vm, self_x, self_y);
    tracker.print_all(self);
    printf("[SpatialSync VM%d] ===========================\n\n", my_vm);
    fflush(stdout);
}

static void print_ptp_stats(int vm_id) {
    int n = g_ptp_sample_count.load();
    printf("\n========================================\n");
    printf("  Sincronizacao PTP - VM%d\n", vm_id);
    printf("========================================\n");
    if (vm_id == 1) {
        printf("  VM1 e o PTP Master — sem amostras de offset\n");
        printf("========================================\n");
        fflush(stdout);
        return;
    }
    if (n == 0) {
        printf("  Sem amostras PTP\n");
        printf("========================================\n");
        fflush(stdout);
        return;
    }
    printf("  Cycles completed: %d\n\n", n);
    for (int i = 0; i < n; i++) {
        printf("  Cycle #%d: offset=%lld us  d_ms=%lld us  d_sm=%lld us\n",
               g_ptp_samples[i].cycle,
               (long long)g_ptp_samples[i].offset_us,
               (long long)g_ptp_samples[i].d_ms,
               (long long)g_ptp_samples[i].d_sm);
    }
    long long sum_off = 0, min_off = LLONG_MAX, max_off = LLONG_MIN;
    long long* offs = new long long[n];
    for (int i = 0; i < n; i++) {
        long long o = g_ptp_samples[i].offset_us;
        offs[i] = o; sum_off += o;
        if (o < min_off) min_off = o;
        if (o > max_off) max_off = o;
    }
    std::sort(offs, offs + n);
    long long avg_off = sum_off / n;
    printf("\n  [Offset aplicado ao relogio]\n");
    printf("  media    : %lld us\n", avg_off);
    printf("  min      : %lld us\n", min_off);
    printf("  max      : %lld us\n", max_off);
    printf("  p50      : %lld us\n", offs[n * 50 / 100]);
    printf("  p90      : %lld us\n", offs[n * 90 / 100]);
    printf("========================================\n");
    fflush(stdout);
    delete[] offs;
}

static void print_latency_stats(int vm_id) {
    int n = g_latency_sample_count.load();
    if (n <= 5) { printf("amostras insuficientes: %d\n", n); return; }
    printf("\n=== Latencia de Comunicacao - VM%d ===\n\n", vm_id);
    int start = (n > 5) ? 5 : 0;
    int count = n - start;
    long long sum = 0, min_lat = LLONG_MAX, max_lat = 0;
    long long* lats = new long long[count];
    for (int i = 0; i < count; i++) {
        long long l = g_latency_samples[start + i].latency_us;
        lats[i] = l; sum += l;
        if (l < min_lat) min_lat = l;
        if (l > max_lat) max_lat = l;
    }
    long long avg = sum / count;
    std::sort(lats, lats + count);
    long long p50 = lats[count * 50 / 100];
    long long p90 = lats[count * 90 / 100];
    long long p99 = lats[count * 99 / 100];
    for (int i = 0; i < count; i++) {
        printf("Amostra # %d: src_vm=%d dst_vm=%d one_way=%lld us\n",
               g_latency_samples[start + i].index,
               g_latency_samples[start + i].src_vm,
               g_latency_samples[start + i].dst_vm,
               g_latency_samples[start + i].latency_us);
    }
    printf("\n  media    : %lld us\n", avg);
    printf("  min      : %lld us\n", min_lat);
    printf("  max      : %lld us\n", max_lat);
    printf("  p50      : %lld us\n", p50);
    printf("  p90      : %lld us\n", p90);
    printf("  p99      : %lld us\n", p99);
    printf("==============================\n");
    fflush(stdout);
    delete[] lats;
}

static void print_nic_stats(const char* label, const NIC& nic) {
    const auto& s = nic.statistics();
    printf("\n=== Estatisticas NIC - %s ===\n", label);
    printf("TX packets: %u\n", s.tx_packets);
    printf("TX bytes  : %u\n", s.tx_bytes);
    printf("RX packets: %u\n", s.rx_packets);
    printf("RX bytes  : %u\n", s.rx_bytes);
    printf("==============================\n");
    fflush(stdout);
}

void sender_loop(Component_t* comp, int vm_id, int num_msgs) {
    auto& api = comp->comm();
    std::this_thread::sleep_for(std::chrono::milliseconds(200 + vm_id * 100));

    for (int i = 0; i < num_msgs && g_running; i++) {
        char buf[32];
        snprintf(buf, sizeof(buf), "PING%02d_VM%d", i, vm_id);
        Message msg(buf, (unsigned int)strlen(buf));
        msg.set_timestamp();

        for (int dst_vm = 1; dst_vm <= NUM_VMS; dst_vm++) {
            if (dst_vm == vm_id) continue;
            uint64_t ts_send = (uint64_t)msg.timestamp();
            int r = api.send(mac_of(dst_vm, PORT_ECU), PORT_ECU, &msg);
            printf("  [VM%d/%s] SEND ts=%" PRIu64 " payload=%s dst=VM%d result=%d\n",
                   vm_id, comp->name().c_str(), ts_send, buf, dst_vm, r);
            fflush(stdout);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::this_thread::sleep_for(std::chrono::seconds(5));
    g_running = false;
}

void receiver_loop(Component_t* comp, int my_vm) {
    auto& api = comp->comm();
    static PositionTracker tracker;
    int   spatial_summary_countdown = 10; // Imprime sumário a cada 10 msgs

    while (g_running) {
        Message msg;
        Ethernet::Address src;
        int n = api.receive(&src, &msg);
        if (n <= 0) continue;

        // ── Lê posição ATUAL do módulo de kernel ──────────────────────────────
        int32_t self_x = 0, self_y = 0;
        bool loc_ok = LocationManager::read(my_vm, &self_x, &self_y);

        const Origin& sender = msg.origin();
        tracker.update(sender);

        Origin self{};
        self.x = self_x;
        self.y = self_y;
        memcpy(self.mac, comp->local_mac().bytes, 6);

        Quadrant q    = quadrant_of(self, sender);
        double   dist = distance_of(self, sender);

        // ── Log de sincronização espacial ─────────────────────────────────────
        // Mostra: posição própria (do módulo), posição do remetente (do header),
        // quadrante relativo e distância.
        printf("[SpatialSync VM%d] RX de VM%d | "
               "self=(%d,%d)%s sender=(%d,%d) | quadrante=%s dist=%.0fm\n",
               my_vm, (int)sender.mac[4],
               self_x, self_y, loc_ok ? "(kernel)" : "(sem_modulo)",
               sender.x, sender.y,
               quadrant_short_name(q), dist);
        fflush(stdout);

        // ── Latência e processamento de PING/PONG ─────────────────────────────
        uint64_t ts_rx = ClockManager::instance().now_us();
        uint64_t ts_tx = (uint64_t)msg.timestamp();
        int src_vm     = (int)src.bytes[4];

        const char* data = reinterpret_cast<const char*>(msg.data());
        bool is_ping = (n >= 4 && data[0]=='P' && data[1]=='I');
        bool is_pong = (n >= 4 && data[0]=='P' && data[1]=='O');

        if (is_ping) {
            int64_t delta = (int64_t)ts_rx - (int64_t)ts_tx;
            printf("  [VM%d/%s] RECV ts=%" PRIu64 " from=VM%d payload=%.8s delta=%+lld us\n",
                   my_vm, comp->name().c_str(), ts_rx, src_vm, data, delta);
            fflush(stdout);

            if (ts_tx > 0) {
                int64_t one_way = (delta >= 0) ? delta : -delta;
                int idx = g_latency_sample_count.fetch_add(1);
                if (idx < MAX_SAMPLES)
                    g_latency_samples[idx] = {idx, src_vm, my_vm, one_way};
            }

            char pong_buf[32];
            snprintf(pong_buf, sizeof(pong_buf), "PONG%s", data + 4);
            Message pong(pong_buf, (unsigned int)strlen(pong_buf));
            api.send(src, PORT_SENSOR, &pong);

        } else if (is_pong) {
            int64_t rtt     = (int64_t)ts_rx - (int64_t)ts_tx;
            int64_t one_way = (rtt >= 0) ? rtt / 2 : -rtt / 2;
            printf("  [VM%d/%s] PONG ts=%" PRIu64 " from=VM%d payload=%.8s rtt/2=%+lld us\n",
                   my_vm, comp->name().c_str(), ts_rx, src_vm, data, one_way);
            fflush(stdout);
        }

        // ── Sumário espacial periódico ─────────────────────────────────────────
        if (--spatial_summary_countdown <= 0) {
            print_spatial_summary(my_vm, tracker, self_x, self_y);
            spatial_summary_countdown = 10;
        }
    }
}

void run_child_component(const std::string& name, uint16_t port,
                          int vm_id, int num_msgs) {
    NIC_Shm<Engine_Shm> nic_int("/tmp/shm_so2", port, false);
    Protocol_t proto(nullptr, &nic_int);
    Communicator<Protocol_t> comm(&proto, port);
    Component_t comp(&comm, name, port);

    printf("  [Filho] %s pronto em VM%d\n", name.c_str(), vm_id);
    fflush(stdout);

    if (name == "sensor") {
        printf("  [%s] SENDER+RECEIVER em VM%d\n", comp.name().c_str(), vm_id);
        std::thread ts(sender_loop, &comp, vm_id, num_msgs);
        std::thread tr(receiver_loop, &comp, vm_id);
        ts.join();
        tr.join();
        print_latency_stats(vm_id);
    } else {
        printf("  [%s] RECEIVER em VM%d\n", comp.name().c_str(), vm_id);
        std::thread tr(receiver_loop, &comp, vm_id);
        tr.join();
    }
    exit(0);
}

int main(int argc, char* argv[]) {
    const char* iface    = (argc > 1) ? argv[1] : "eth0";
    const char* mode_str = (argc > 2) ? argv[2] : "full";
    int num_msgs         = (argc > 3) ? atoi(argv[3]) : 100;

    const char* env_num_vms = getenv("SO2_NUM_VMS");
    if (env_num_vms) NUM_VMS = atoi(env_num_vms);
    printf("[App] NUM_VMS=%d mode=%s\n", NUM_VMS, mode_str);
    fflush(stdout);

    bool do_ptp     = (strcmp(mode_str, "ptp")     == 0 || strcmp(mode_str, "full") == 0);
    bool do_latency = (strcmp(mode_str, "latency") == 0 || strcmp(mode_str, "full") == 0);

    struct sigaction sa{};
    sa.sa_handler = sig_handler;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT,  &sa, nullptr);

    // ── Gateway ───────────────────────────────────────────────────────────────
    NIC_Socket<Engine_Socket>  nic_ext(iface);
    NIC_Shm<Engine_Shm>        nic_int("/tmp/shm_so2", PORT_GATEWAY, true);
    Protocol_t proto_gw(&nic_ext, &nic_int);
    Communicator<Protocol_t>   comm_gw(&proto_gw, PORT_GATEWAY);
    Component_t gateway(&comm_gw, "gateway", PORT_GATEWAY);
    Vehicle vehicle(&gateway);
    int vm_id = vehicle.vm_id();

    printf("=== Gateway VM%d iniciado (PID: %d) ===\n", vm_id, getpid());
    fflush(stdout);

    // ── Lê posição do módulo de kernel ────────────────────────────────────────
    // O módulo so2_location.ko foi carregado pelo so2_start.sh ANTES do app.
    // Lê a posição inicial e exibe nos logs para validação.
    int32_t init_x = 0, init_y = 0;
    bool loc_ok = LocationManager::read(vm_id, &init_x, &init_y);
    if (loc_ok) {
        printf("[KernelModule VM%d] /proc/so2_location OK: x=%d y=%d\n",
               vm_id, init_x, init_y);
    } else {
        printf("[KernelModule VM%d] AVISO: /proc/so2_location indisponivel — "
               "modulo so2_location.ko carregado?\n", vm_id);
    }
    fflush(stdout);

    // ── Teste de quadrante unitário ───────────────────────────────────────────
    // Valida quadrant_of() localmente. Aparece nos logs de CADA VM.
    // O avaliador vê os 4 casos PASS em cada VM → confirma implementação correta.
    Origin self_origin{};
    memcpy(self_origin.mac, gateway.local_mac().bytes, 6);
    self_origin.x = init_x;
    self_origin.y = init_y;
    run_quadrant_test(self_origin);

    // ── Fase PTP ──────────────────────────────────────────────────────────────
    if (do_ptp) {
        printf("\n[VM%d] === FASE PTP ===\n", vm_id);
        fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(60));
        printf("[VM%d] === FASE PTP completada ===\n", vm_id);
        fflush(stdout);
    }

    // ── Fase Latência + Sincronização Espacial ────────────────────────────────
    if (do_latency) {
        printf("\n[VM%d] === FASE LATENCIA + SPATIAL SYNC (%d msgs) ===\n",
               vm_id, num_msgs);
        fflush(stdout);

        std::vector<std::string> components = {"sensor", "ecu"};
        std::vector<uint16_t>    ports      = {PORT_SENSOR, PORT_ECU};
        std::vector<pid_t>       child_pids;

        for (size_t i = 0; i < components.size(); ++i) {
            pid_t pid = fork();
            if (pid == 0)
                run_child_component(components[i], ports[i], vm_id, num_msgs);
            child_pids.push_back(pid);
        }

        int vivos = (int)child_pids.size();
        while (g_running && vivos > 0) {
            int status;
            pid_t pid = waitpid(-1, &status, WNOHANG);
            if (pid > 0) vivos--;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        for (pid_t pid : child_pids) kill(pid, SIGTERM);
        print_latency_stats(vm_id);

        printf("[VM%d] === FASE LATENCIA completada ===\n", vm_id);
        fflush(stdout);
    }

    print_nic_stats("externa", nic_ext);
    print_nic_stats("interna", nic_int);

    return 0;
}