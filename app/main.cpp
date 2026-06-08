/*
 * main.cpp — INE5424 SO2 / 2026-1 — Grupo A6
 * VMs 1-4  → RCU (Road Control Unit / RSU)
 * VMs 5-24 → LocationSensor (veículo)
 *
 * Modos:
 *   latency  — P4: LOC broadcast + RSP unicast, coleta latência
 *   pubsub   — P5: Interest/Response time-triggered (TEDSType)
 *   full     — latency + pubsub
 *   ptp      — só fase PTP (60s)
 */
#include "vehicle.h"
#include "rcu.h"
#include "sensor.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <thread>
#include <chrono>
#include <signal.h>

static std::atomic<bool> g_running{true};
static void sig_handler(int) { g_running = false; }

static void quadrant_test(int vm_id, int32_t sx, int32_t sy) {
    printf("\n[QuadrantTest VM%d] pos=(%d,%d)\n", vm_id, sx, sy);
    struct { const char* name; Quadrant exp; int32_t dx,dy; } cases[] = {
        {"11",QD11,+10,+10},{"01",QD01,-10,+10},
        {"10",QD10,+10,-10},{"00",QD00,-10,-10},
    };
    int pass=0;
    for (auto& c : cases) {
        Origin self{},other{};
        self.x=sx; self.y=sy; other.x=sx+c.dx; other.y=sy+c.dy;
        bool ok=(quadrant_of(self,other)==c.exp);
        printf("  quad %s: %s\n",c.name,ok?"PASS":"FAIL");
        if(ok) pass++;
    }
    printf("[QuadrantTest VM%d] %d/4\n\n",vm_id,pass);
    fflush(stdout);
}

int main(int argc, char* argv[]) {
    const char* iface    = (argc>1)?argv[1]:"eth0";
    const char* mode_str = (argc>2)?argv[2]:"latency";
    int         num_msgs = (argc>3)?atoi(argv[3]):40;

    struct sigaction sa{}; sa.sa_handler=sig_handler;
    sigaction(SIGTERM,&sa,nullptr); sigaction(SIGINT,&sa,nullptr);

    Vehicle::ExternalNIC    nic_ext(iface);
    Vehicle::InternalNIC    nic_int("/tmp/shm_so2",5000,true);
    Vehicle::Protocol_t     proto(&nic_ext,&nic_int);
    Vehicle::Communicator_t comm(&proto,5000);
    Vehicle::Component_t    gateway(&comm,"gateway",5000);
    Vehicle                 vehicle(&gateway);

    int vm_id   = vehicle.vm_id();
    bool is_rsu = (vm_id>=1 && vm_id<=4);

    printf("\n=== VM%d [%s] mode=%s msgs=%d ===\n",
           vm_id, is_rsu?"RSU":"VEICULO", mode_str, num_msgs);
    fflush(stdout);

    int32_t ix=0, iy=0;
    bool ok=LocationManager::read(&ix,&iy);
    printf("[KernelModule VM%d] /proc/so2_location %s: pos=(%d,%d)\n",
           vm_id, ok?"OK":"INDISPONIVEL", ix, iy);
    fflush(stdout);

    quadrant_test(vm_id, ix, iy);

    bool do_ptp     = strcmp(mode_str,"ptp")==0    || strcmp(mode_str,"full")==0;
    bool do_latency = strcmp(mode_str,"latency")==0 || strcmp(mode_str,"full")==0;
    bool do_pubsub  = strcmp(mode_str,"pubsub")==0  || strcmp(mode_str,"full")==0;

    if (do_ptp) {
        printf("[VM%d] === FASE PTP (60s) ===\n",vm_id); fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(60));
        printf("[VM%d] === PTP concluido ===\n",vm_id); fflush(stdout);
    }
    if (do_latency) {
        printf("[VM%d] === FASE %s (latency) ===\n",vm_id,is_rsu?"RCU":"SENSOR");
        fflush(stdout);
        if (is_rsu) RCU::run(comm,vm_id,g_running);
        else        LocationSensor::run(comm,vm_id,num_msgs,g_running);
        // reseta g_running para a fase pubsub se vier depois
        if (do_pubsub) g_running = true;
    }
    if (do_pubsub) {
        printf("[VM%d] === FASE %s (pubsub) ===\n",vm_id,is_rsu?"RCU-PRODUCER":"SENSOR-CONSUMER");
        fflush(stdout);
        // duração da fase pubsub = num_msgs * 0.5s (mesma granularidade do latency)
        int duration_s = (num_msgs > 0) ? (num_msgs / 2) : 20;
        if (duration_s < 10) duration_s = 10;
        if (is_rsu) RCU::run_pubsub(comm,vm_id,g_running);
        else        LocationSensor::run_pubsub(comm,vm_id,duration_s,g_running);
    }
    return 0;
}