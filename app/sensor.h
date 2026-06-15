#pragma once
#include "spatial.h"
#include "vehicle.h"
#include "smart_data.h"
#include "../lib/time/clock_manager.h"
#include <cstdio>
#include <cstring>
#include <climits>
#include <atomic>
#include <thread>
#include <chrono>
#include <algorithm>

class LocationSensor {
public:
    struct Stats {
        static const int MAX = 50000;
        struct Sample { int idx; int src_vm; long long lat_us; };
        Sample data[MAX]; int n = 0;
        void record(int src_vm, long long lat) { if (n < MAX) data[n++] = {n,src_vm,lat}; }
        void print(int vm_id) const {
            int start = (n>3?3:0), count = n-start;
            if (count<=0) { printf("\n[VM%d] sem amostras\n",vm_id); return; }
            long long sum=0, minv=LLONG_MAX, maxv=0;
            long long* lats = new long long[count];
            for (int i=0;i<count;i++) {
                long long l=data[start+i].lat_us; lats[i]=l; sum+=l;
                if(l<minv)minv=l; if(l>maxv)maxv=l;
            }
            std::sort(lats,lats+count);
            printf("\n=== Latencia VM%d (%d amostras) ===\n"
                   "  media=%lld us  min=%lld us  max=%lld us\n"
                   "  p50=%lld us    p90=%lld us\n================\n",
                   vm_id,count,sum/count,minv,maxv,
                   lats[count*50/100],lats[count*90/100]);
            fflush(stdout); delete[] lats;
        }
    };

    // ── modo latency (P4) ────────────────────────────────────────────────────
    static void run(Vehicle::Communicator_t& comm, int vm_id,
                    int num_msgs, std::atomic<bool>& running)
    {
        PositionTracker tracker; Stats stats;
        std::atomic<int> sent{0}, rsps{0};

        std::this_thread::sleep_for(
            std::chrono::milliseconds(200 + (vm_id-4)*100));

        std::thread producer([&]() {
            for (int i=0; i<num_msgs && running; i++) {
                Origin self{};
                memcpy(self.mac, comm.address().bytes, 6);
                LocationManager::read(&self.x, &self.y);
                char buf[64];
                snprintf(buf,sizeof(buf),"LOC vm=%d x=%d y=%d seq=%d",
                         vm_id,self.x,self.y,i);
                Message msg(buf,(unsigned)strlen(buf));
                msg.set_origin(self);
                comm.send(&msg); sent++;
                printf("[Sensor VM%d] LOC#%d pos=(%d,%d)\n",vm_id,i,self.x,self.y);
                fflush(stdout);
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            std::this_thread::sleep_for(std::chrono::seconds(15));
            running = false;
        });

        while (running) {
            Message msg; Ethernet::Address src_mac;
            if (comm.receive(&src_mac,&msg)<=0) continue;
            int src_vm=src_mac.bytes[4];
            if (src_vm==vm_id) continue;

            Origin self{};
            memcpy(self.mac,comm.address().bytes,6);
            LocationManager::read(&self.x,&self.y);

            const Origin& sender=msg.origin();
            tracker.update(sender);
            Quadrant q=quadrant_of(self,sender);
            double dist=distance_of(self,sender);
            long long lat=llabs((long long)(
                ClockManager::instance().now_us()-(uint64_t)msg.timestamp()));
            const char* data=(const char*)msg.data();

            if (strncmp(data,"RSP",3)==0) {
                rsps++;
                printf("[SpatialSync VM%d] RSP VM%d pos=(%d,%d) quad=%s dist=%.0fm lat=%lld us\n",
                       vm_id,src_vm,sender.x,sender.y,quadrant_name(q),dist,lat);
                fflush(stdout);
                stats.record(src_vm,lat);
            } else if (strncmp(data,"LOC",3)==0) {
                printf("[SpatialSync VM%d] LOC VM%d pos=(%d,%d) quad=%s dist=%.0fm\n",
                       vm_id,src_vm,sender.x,sender.y,quadrant_name(q),dist);
                fflush(stdout);
            }
        }
        producer.join();
        printf("[Sensor VM%d] fim: %d enviados %d RSP\n",vm_id,(int)sent,(int)rsps);
        stats.print(vm_id);
    }

    // ── modo pubsub (P5) ─────────────────────────────────────────────────────
    // Veículo é CONSUMER de POSITION/QUADRANT (RSUs) e PRODUCER de VELOCITY
    static void run_pubsub(Vehicle::Communicator_t& comm, int vm_id,
                           int duration_s, std::atomic<bool>& running)
    {
        printf("[Sensor-PubSub VM%d] iniciando como CONSUMER+PRODUCER...\n", vm_id);
        fflush(stdout);

        // Escalonamento: cada veículo espera um pouco antes de subscrever
        // para não inundar a rede no mesmo instante
        std::this_thread::sleep_for(
            std::chrono::milliseconds(300 + (vm_id - 5) * 50));

        // PRODUCER de VELOCITY: dois reads de /proc/so2_location separados
        // por 500ms (coincide com o período do timer do kernel). Velocidade em m/s.
        SmartData sd_vel(TEDSType::VELOCITY, SmartData::Role::PRODUCER, comm);
        sd_vel.set_producer([vm_id]() -> ResponseMsg {
            int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            LocationManager::read(&x0, &y0);
            uint64_t t0 = ClockManager::instance().now_us();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            LocationManager::read(&x1, &y1);
            uint64_t t1 = ClockManager::instance().now_us();
            double dx = x1 - x0, dy = y1 - y0;
            double dt_s = (t1 - t0) / 1e6;
            float v = (dt_s > 0.0) ? (float)(std::sqrt(dx*dx + dy*dy) / dt_s)
                                   : 0.0f;
            printf("[PubSub-VELOCITY VM%d] speed=%.2f m/s dp=(%d,%d)\n",
                   vm_id, v, x1 - x0, y1 - y0);
            fflush(stdout);
            ResponseMsg r{};
            response_set_velocity(r, v);
            return r;
        });
        sd_vel.start();

        // Subscreve POSITION a cada 1s
        SmartData sd_pos(TEDSType::POSITION, SmartData::Role::CONSUMER, comm);
        sd_pos.subscribe(1'000'000);  // 1s em microsegundos

        // Subscreve QUADRANT a cada 2s
        SmartData sd_quad(TEDSType::QUADRANT, SmartData::Role::CONSUMER, comm);
        sd_quad.subscribe(2'000'000);

        auto deadline = std::chrono::steady_clock::now()
                      + std::chrono::seconds(duration_s);

        int pos_count = 0, quad_count = 0;

        while (running && std::chrono::steady_clock::now() < deadline) {
            ResponseMsg r{};

            if (sd_pos.get(r, 1500)) {
                int32_t x=0, y=0;
                response_get_position(r, x, y);
                printf("[PubSub VM%d] POSITION recebida: pos=(%d,%d)\n",
                       vm_id, x, y);
                fflush(stdout);
                pos_count++;
            }

            if (sd_quad.get(r, 500)) {
                printf("[PubSub VM%d] QUADRANT recebido: quad=%s\n",
                       vm_id, response_get_quadrant(r));
                fflush(stdout);
                quad_count++;
            }
        }

        sd_vel.stop();
        sd_pos.stop();
        sd_quad.stop();

        printf("[PubSub VM%d] fim: %d POSITION + %d QUADRANT recebidos\n",
               vm_id, pos_count, quad_count);
        fflush(stdout);
        running = false;
    }
};