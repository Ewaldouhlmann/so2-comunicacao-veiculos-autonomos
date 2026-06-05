#include "vehicle.h"
#include "test_config.h"
#include "clock_manager.h"
#include "ptp_master.h"
#include "ptp_slave.h"

#include "nic_shm.h"
#include "nic_socket.h"
#include "protocol.h"
#include "communicator.h"
#include "message.h"

#include <sched.h>
#include <sys/wait.h>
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
static const int      NUM_VMS = 5;

static const uint16_t PORT_GATEWAY    = 5000;
static const uint16_t PORT_SENSOR     = 5001;
static const uint16_t PORT_ECU        = 5002;
static const uint16_t PORT_POWERTRAIN = 5003; 

using NIC_Ext       = Vehicle::ExternalNIC;
using NIC_Int       = Vehicle::InternalNIC;
using Protocol_t    = Vehicle::Protocol_t;
using Component_t   = Vehicle::Component_t;

static std::atomic<bool> g_running{true};
static void sig_handler(int) { g_running = false; }

// ── Configuração global de testes ─────────────────────────────────────────────
static TestConfig g_test_config;

// ── Armazenamento de amostras ─────────────────────────────────────────────────
struct Sample {
    int       src_vm;
    int       index;
    uint16_t  src_port;
    long long latency_us;
};

static Sample   g_samples[MAX_SAMPLES];
static std::atomic<int> g_sample_count{0};

// ── MAC de um Vehicle pelo ID ─────────────────────────────────────────────────
static Ethernet::Address mac_of(int vm_id, uint16_t port) {
    Ethernet::Address a = {};
    a.bytes[0] = 0x02;
    a.bytes[4] = (uint8_t)vm_id;
    a.bytes[5] = (uint8_t)port % 256;
    return a;
}

// ── Estatísticas finais ───────────────────────────────────────────────────────
static void print_stats(int vm_id) {
    int n = g_sample_count.load();

    printf("\n=== Latencia de Comunicação - VM%d ===\n", vm_id);

    if (n == 0) {
        printf("média    : N/A\n");
        printf("mín      : N/A\n");
        printf("máx      : N/A\n");
        printf("p50      : N/A\n");
        printf("p90      : N/A\n");
        printf("p99      : N/A\n");
        printf("Total de amostras coletadas: 0\n");
        printf("==============================\n");
        fflush(stdout);
        return;
    }

    // ignorar as primeiras 10 amostras (warmup) se houver amostras suficientes
    int start = (n > 10) ? 10 : 0;
    int count = n - start;

    printf("Total de amostras coletadas: %d", n);
    if (start > 0) printf(" (ignorando as primeiras %d de warmup)", start);
    printf("\n");

    long long sum = 0;
    long long min_lat = LLONG_MAX, max_lat = 0;
    long long * lats = new long long[count];

    for (int i = 0; i < count; i++) {
        long long l = g_samples[start + i].latency_us;
        lats[i] = l;
        sum += l;
        if (l < min_lat) min_lat = l;
        if (l > max_lat) max_lat = l;
    }

    long long avg = sum / count;

    std::sort(lats, lats + count);
    long long p50 = lats[count * 50 / 100];
    long long p90 = lats[count * 90 / 100];
    long long p99 = lats[count * 99 / 100];

    for (int i = 0; i < count; i++) {
        printf("amostra #%d: src_vm=%d src_port=%d one_way=%lld us\n",
               g_samples[start + i].index, g_samples[start + i].src_vm,
               g_samples[start + i].src_port, g_samples[start + i].latency_us);
    }
    printf("média    : %lld µs\n", avg);
    printf("mín      : %lld µs\n", min_lat);
    printf("máx      : %lld µs\n", max_lat);
    printf("p50      : %lld µs\n", p50);
    printf("p90      : %lld µs\n", p90);
    printf("p99      : %lld µs\n", p99);
    printf("==============================\n");
    fflush(stdout);

    delete[] lats;
}

void sender_loop(Component_t * comp, int vm_id, int num_msgs) {
    // Accedemos a la API del comunicador mediante el atributo
    auto& api = comp->comm();

    // Obtener configuración del componente
    const ComponentConfig* cfg = g_test_config.find_config(vm_id, comp->name());
    if (!cfg) {
        printf("  [%s] Configuração não encontrada para VM%d\n", comp->name().c_str(), vm_id);
        return;
    }

    // Se msg_count == 0, apenas recebe (não envia)
    if (cfg->msg_count == 0) {
        printf("  [%s port=%d] configurado apenas para receber\n",
                comp->name().c_str(), comp->port());
        return;
    }

    // ── sender: manda PING para o mesmo componente em todos os outros vehicles
    std::this_thread::sleep_for(std::chrono::milliseconds(500));


    for (int i = 0; i < cfg->msg_count; i++) {
        char buf[32];
        snprintf(buf, sizeof(buf), "PING%d", i);
        Message msg(buf, (unsigned int)strlen(buf));
        // Timestamp is automatically captured by Communicator::send() via ClockManager

        for (int dst_vm = 2; dst_vm <= 2; dst_vm++) {
            printf("  [%s] enviando PING%d para VM%d...\n",
                comp->name().c_str(), i, dst_vm);
            int r = api.send(mac_of(dst_vm, PORT_ECU), PORT_ECU, &msg); // Send to ecus
            printf("  [%s] send -> %02X:%02X:%02X:%02X:%02X:%02X port=%d resultado=%d\n",
                comp->name().c_str(),
                mac_of(dst_vm, PORT_ECU).bytes[0], mac_of(dst_vm, PORT_ECU).bytes[1],
                mac_of(dst_vm, PORT_ECU).bytes[2], mac_of(dst_vm, PORT_ECU).bytes[3],
                mac_of(dst_vm, PORT_ECU).bytes[4], mac_of(dst_vm, PORT_ECU).bytes[5],
                PORT_ECU, r);
            fflush(stdout);
        }

        if (cfg->delay_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(cfg->delay_ms));
        }
    }

    std::this_thread::sleep_for(std::chrono::seconds(10));
    g_running = false;
    return;
}

void receiver_loop(Component_t * comp) {
    auto& api = comp->comm();

    while (g_running) {
        Message msg;
        Ethernet::Address src;
        const Ethernet::Address my_mac = comp->local_mac();
        // La entrada a la red es el Communicator
        int n = api.receive(&src, &msg);
        if (n <= 0) continue;

        printf("  [%s] recebeu %d bytes de %02X:%02X:%02X:%02X:%02X:%02X\n",
               comp->name().c_str(), n,
               src.bytes[0], src.bytes[1], src.bytes[2],
               src.bytes[3], src.bytes[4], src.bytes[5]);
        fflush(stdout);

        const char * data = reinterpret_cast<const char *>(msg.data());
        bool is_ping = (n >= 4 && data[0]=='P' && data[1]=='I');
        bool is_pong = (n >= 4 && data[0]=='P' && data[1]=='O');

        if (is_ping) {
            // responder unicast ao remetente
            char pong_buf[32];
            const char * orig = reinterpret_cast<const char *>(msg.data());
            snprintf(pong_buf, sizeof(pong_buf), "PONG%s", orig + 4); // PONG + número
            Message pong(pong_buf, (unsigned int)strlen(pong_buf));
            // Timestamp is automatically captured by Communicator::send() via ClockManager

            int r = api.send(src, PORT_SENSOR, &pong); // Send to sensor
            printf("  [%s] PONG enviado para %02X:%02X:%02X:%02X:%02X:%02X resultado=%d\n",
                   comp->name().c_str(),
                   src.bytes[0], src.bytes[1], src.bytes[2],
                   src.bytes[3], src.bytes[4], src.bytes[5], r);
            fflush(stdout);

        } else if (is_pong) {
            printf("  [%s] PONG recebido! calculando RTT...\n",
                comp->name().c_str());
            fflush(stdout);

            long long ts_rx = static_cast<long long>(ClockManager::instance().now_us());
            long long ts_tx  = msg.timestamp();
            long long rtt     = ts_rx - ts_tx;
            long long one_way = rtt / 2;

            printf("  [%s] ts_tx=%lld us one_way=%lld us\n",
                   comp->name().c_str(), ts_tx, one_way);
            fflush(stdout);

            if (ts_tx > 0 && ts_rx > ts_tx) {
                int idx = g_sample_count.fetch_add(1);
                printf("  [%s] armazenando amostra #%d: src_vm=%d src_port=%d one_way=%lld us\n",
                       comp->name().c_str(), idx, (int)src.bytes[4], comp->port(), one_way);
                fflush(stdout);
                if (idx < MAX_SAMPLES) {
                    g_samples[idx] = {(int)src.bytes[5], idx, comp->port(), one_way};
                }
            }
        }
    }
}


// --- Lógica para los procesos hijos (Sensor, ECU, etc.) ---
void run_child_component(const std::string& name, uint16_t port, int vm_id, int num_msgs) {

    NIC_Shm<Engine_Shm> nic_int("/tmp/shm_so2", port, false);
    Protocol_t proto(nullptr, &nic_int);
    Component_t comp(&proto, name, port);

    std::cout << "  [Hijo] " << name << " listo en VM" << vm_id << std::endl;

    // Obtener configuração do componente
    const ComponentConfig* cfg = g_test_config.find_config(vm_id, name);
    bool is_sender = cfg && cfg->msg_count > 0;

    // if (is_sender) {
    if (vm_id == 1 && name == "sensor") {
        // printf("  [%s] SENDER\n", comp.name().c_str());
        std::thread ts_sender(sender_loop, &comp, vm_id, num_msgs);
        std::thread tr_sender(receiver_loop, &comp);
        ts_sender.join();
        tr_sender.join();
    } else {
        // printf("  [%s] RECEIVER\n", comp.name().c_str());
        std::thread tr_receiver(receiver_loop, &comp);
        tr_receiver.join();    
    }
    
    exit(0);
}

int main(int argc, char* argv[]) {
    const char* iface = (argc > 1) ? argv[1] : "eth0";
    const char* csv_file = (argc > 2) ? argv[2] : "test/communication/tests.csv";

    struct sigaction sa{};
    sa.sa_handler = sig_handler;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT,  &sa, nullptr);

    // Carregar configurações do CSV
    try {
        g_test_config.load_from_csv(csv_file);
        g_test_config.print();
    } catch (const std::exception& e) {
        fprintf(stderr, "Erro ao carregar configuração: %s\n", e.what());
        return 1;
    }

    // --- EL GATEWAY (Proceso Padre) ---
    // El Gateway es el único con visión doble (Socket + SHM)
    NIC_Socket<Engine_Socket> nic_ext(iface);
    NIC_Shm<Engine_Shm>    nic_int("/tmp/shm_so2", PORT_GATEWAY, true); // Creador de la SHM
    Protocol_t proto_gw(&nic_ext, &nic_int);
    Component_t gateway(&proto_gw, "gateway", PORT_GATEWAY);

    Vehicle vehicle(&gateway);
    int vm_id = vehicle.vm_id();

    std::cout << "=== Gateway VM" << vm_id << " iniciado (PID: " << getpid() << ") ===" << std::endl;

    // --- CONFIGURATION AND START OF PTP ---
    // PTPMaster* master = nullptr;
    // PTPSlave*  slave  = nullptr;

    // auto* gw_comm = &gateway.comm();

    // if (vm_id == 1) {
    //     std::cout << "  [PTP] VM1 detectada: Instanciando PTPMaster..." << std::endl;
    //     master = new PTPMaster(gw_comm);
    //     master->start();
    // } else {
    //     std::cout << "  [PTP] VM" << vm_id << " detectada: Instanciando PTPSlave..." << std::endl;
    //     slave = new PTPSlave(gw_comm);
    //     slave->start();
    // }

    // --- FORK DE COMPONENTES ---
    // Extrair componentes únicos da configuração para esta VM
    std::vector<std::pair<std::string, uint16_t>> components_to_fork;
    for (const auto& cfg : g_test_config.get_configs()) {
        if (cfg.vm_id == vm_id && cfg.name != "gateway") {
            // Verificar se já existe
            bool already_added = false;
            for (const auto& comp : components_to_fork) {
                if (comp.first == cfg.name) {
                    already_added = true;
                    break;
                }
            }
            if (!already_added) {
                components_to_fork.push_back({cfg.name, cfg.port});
            }
        }
    }

    int num_msgs = 100; // valor padrão
    for (const auto& cfg : g_test_config.get_configs()) {
        if (cfg.vm_id == vm_id) {
            num_msgs = cfg.num_messages;
            break;
        }
    }

    std::vector<pid_t> child_pids;
    for (const auto& comp : components_to_fork) {
        pid_t pid = fork();
        if (pid == 0) {
            run_child_component(comp.first, comp.second, vm_id, num_msgs);
            exit(0);
        } else if (pid > 0) {
            child_pids.push_back(pid);
        }
    }

    // --- BUCLE GATEWAY ---
    int componentes_vivos = child_pids.size();
    while (g_running && componentes_vivos > 0) {
        int status;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        if (pid > 0) {
            componentes_vivos--;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // if (master) {
    //     master->stop();
    //     delete master;
    // }
    // if (slave) {
    //     slave->stop();
    //     delete slave;
    // }

    if (componentes_vivos > 0) {
        for (pid_t pid : child_pids) {
            kill(pid, SIGTERM);
        }
    }    

    std::this_thread::sleep_for(std::chrono::seconds(1));

    print_stats(vm_id);

    fflush(stdout);

    return 0;
}