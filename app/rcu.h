#pragma once
#include "spatial.h"
#include "vehicle.h"
#include "smart_data.h"
#include <cstdio>
#include <cstring>
#include <atomic>

class RCU {
public:
    static const char* quad_label(int rsu_id) {
        switch (rsu_id) {
            case 1: return "11"; case 2: return "01";
            case 3: return "10"; case 4: return "00";
            default: return "??";
        }
    }

    // ── modo latency (P4) ────────────────────────────────────────────────────
    static void run(Vehicle::Communicator_t& comm, int vm_id,
                    std::atomic<bool>& running)
    {
        PositionTracker tracker;
        int msgs = 0;
        printf("[RCU VM%d/quad=%s] aguardando...\n", vm_id, quad_label(vm_id));
        fflush(stdout);

        while (running) {
            Message msg;
            Ethernet::Address src_mac;
            if (comm.receive(&src_mac, &msg) <= 0) continue;
            int src_vm = src_mac.bytes[4];
            if (src_vm == vm_id) continue;

            Origin self{};
            memcpy(self.mac, comm.address().bytes, 6);
            LocationManager::read(&self.x, &self.y);

            const Origin& sender = msg.origin();
            tracker.update(sender);
            Quadrant q  = quadrant_of(self, sender);
            double dist = distance_of(self, sender);
            msgs++;

            printf("[RCU VM%d] RX VM%d pos=(%d,%d) quad=%s dist=%.0fm\n",
                   vm_id, src_vm, sender.x, sender.y, quadrant_name(q), dist);
            fflush(stdout);

            char reply[80];
            snprintf(reply, sizeof(reply), "RSP vm=%d x=%d y=%d quad=%s",
                     vm_id, self.x, self.y, quad_label(vm_id));
            Message rsp(reply, (unsigned)strlen(reply));
            rsp.set_origin(self);
            comm.send(src_mac, 5000, &rsp);

            if (msgs % 10 == 0) {
                printf("[RCU VM%d] === %d VMs conhecidas ===\n", vm_id, tracker.count());
                tracker.print_all(self);
                fflush(stdout);
            }
        }
        printf("[RCU VM%d] encerrado (%d msgs)\n", vm_id, msgs);
    }

    // ── modo pubsub (P5) ─────────────────────────────────────────────────────
    // RSU é PRODUCER de POSITION/QUADRANT e CONSUMER de VELOCITY dos veículos
    static void run_pubsub(Vehicle::Communicator_t& comm, int vm_id,
                           std::atomic<bool>& running)
    {
        printf("[RCU-PubSub VM%d/quad=%s] iniciando como PRODUCER+CONSUMER...\n",
               vm_id, quad_label(vm_id));
        fflush(stdout);

        // PRODUCER de POSITION
        SmartData sd_pos(TEDSType::POSITION, SmartData::Role::PRODUCER, comm);
        sd_pos.set_producer([&comm, vm_id]() -> ResponseMsg {
            Origin self{};
            memcpy(self.mac, comm.address().bytes, 6);
            LocationManager::read(&self.x, &self.y);
            ResponseMsg r{};
            response_set_position(r, self.x, self.y);
            printf("[RCU-PubSub VM%d] POSITION response pos=(%d,%d)\n",
                   vm_id, self.x, self.y);
            fflush(stdout);
            return r;
        });

        // PRODUCER de QUADRANT
        SmartData sd_quad(TEDSType::QUADRANT, SmartData::Role::PRODUCER, comm);
        sd_quad.set_producer([vm_id]() -> ResponseMsg {
            ResponseMsg r{};
            response_set_quadrant(r, quad_label(vm_id));
            printf("[RCU-PubSub VM%d] QUADRANT response quad=%s\n",
                   vm_id, quad_label(vm_id));
            fflush(stdout);
            return r;
        });

        // CONSUMER de VELOCITY: pede velocidade dos veículos do quadrante a cada 2s.
        // O Interest em broadcast faz com que os veículos no mesmo quadrante
        // comecem a calcular e enviar sua velocidade periodicamente.
        SmartData sd_vel(TEDSType::VELOCITY, SmartData::Role::CONSUMER, comm);
        sd_vel.subscribe(2'000'000);  // 2s em microsegundos

        sd_pos.start();
        sd_quad.start();

        printf("[RCU-PubSub VM%d] aguardando Interests e coletando VELOCITY...\n", vm_id);
        fflush(stdout);

        int vel_count = 0;
        while (running) {
            ResponseMsg r{};
            if (sd_vel.get(r, 200)) {
                float v = response_get_velocity(r);
                printf("[RCU-PubSub VM%d] VELOCITY recebida: %.2f m/s\n", vm_id, v);
                fflush(stdout);
                vel_count++;
            }
        }

        sd_vel.stop();
        sd_pos.stop();
        sd_quad.stop();
        printf("[RCU-PubSub VM%d] encerrado (%d VELOCITY recebidas)\n", vm_id, vel_count);
    }
};