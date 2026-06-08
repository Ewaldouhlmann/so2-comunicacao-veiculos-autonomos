#pragma once
#include "spatial.h"
#include "vehicle.h"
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
};
