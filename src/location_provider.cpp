/**
 * location_provider.cpp
 * Daemon de coordenadas para o projeto SO2 INE5424.
 * Uso: ./location_provider <vm_id>
 *
 * Usa jiffies do kernel (/proc/uptime) como base de tempo para o movimento,
 * em vez de rand() puro. Isso garante que a posição é derivada de um tick
 * global ao kernel da VM — todos os processos da mesma VM que lerem
 * /proc/uptime no mesmo instante verão o mesmo valor de jiffies.
 *
 * HZ=100 (Alpine Linux / RISC-V padrão): 1 jiffy = 10ms.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <csignal>
#include <unistd.h>
#include <stdint.h>

static volatile int g_running = 1;

static void sig_handler(int) {
    g_running = 0;
}

// Lê /proc/uptime e retorna o número de jiffies desde o boot.
// uptime (segundos) * HZ = jiffies. HZ=100 no Alpine/RISC-V.
static uint64_t read_jiffies(void) {
    FILE * f = fopen("/proc/uptime", "r");
    if (!f) return 0;
    double uptime = 0.0;
    fscanf(f, "%lf", &uptime);
    fclose(f);
    return (uint64_t)(uptime * 100.0);  // HZ = 100
}

int main(int argc, char * argv[]) {

    if (argc < 2) {
        fprintf(stderr, "uso: %s <vm_id>\n", argv[0]);
        return 1;
    }

    int vm_id = atoi(argv[1]);
    if (vm_id < 1 || vm_id > 16) {
        fprintf(stderr, "[location_provider] vm_id inválido: %d\n", vm_id);
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sig_handler;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT,  &sa, NULL);

    // Posição inicial determinística (seed = vm_id, igual ao LocationManager)
    srand((unsigned int)vm_id);
    int x = (rand() % 2000) - 1000;
    int y = (rand() % 2000) - 1000;

    char path_final[64];
    char path_tmp[72];
    snprintf(path_final, sizeof(path_final), "/tmp/so2_loc_%d",     vm_id);
    snprintf(path_tmp,   sizeof(path_tmp),   "/tmp/so2_loc_%d.tmp", vm_id);

    uint64_t j0 = read_jiffies();
    printf("[location_provider] VM%d iniciado — pos inicial: x=%d y=%d  (jiffies=%llu)\n",
           vm_id, x, y, (unsigned long long)j0);
    fflush(stdout);

    uint64_t last_jiffy = j0;

    while (g_running) {

        // Dorme 500ms
        struct timespec ts;
        ts.tv_sec  = 0;
        ts.tv_nsec = 500000000L;
        nanosleep(&ts, NULL);

        if (!g_running) break;

        // Lê jiffies atuais do kernel
        uint64_t now_jiffy = read_jiffies();
        uint64_t elapsed   = now_jiffy - last_jiffy;

        // Deriva dx/dy dos jiffies atuais, misturado com vm_id para
        // que VMs diferentes produzam trajetórias distintas no mesmo instante.
        uint32_t seed_x = (uint32_t)((now_jiffy * (uint64_t)(vm_id * 3 + 1)) ^ (now_jiffy >> 3));
        uint32_t seed_y = (uint32_t)((now_jiffy * (uint64_t)(vm_id * 7 + 5)) ^ (now_jiffy << 2));

        int dx = (int)(seed_x % 21) - 10;  // [-10, +10] m/ciclo
        int dy = (int)(seed_y % 21) - 10;
        x += dx;
        y += dy;
        last_jiffy = now_jiffy;

        // Escrita atômica via rename()
        FILE * f = fopen(path_tmp, "w");
        if (f) {
            fprintf(f, "x=%d y=%d jiffies=%llu elapsed=%llu\n",
                    x, y,
                    (unsigned long long)now_jiffy,
                    (unsigned long long)elapsed);
            fflush(f);
            fclose(f);
            rename(path_tmp, path_final);
        } else {
            fprintf(stderr, "[location_provider] erro ao abrir %s\n", path_tmp);
        }

        printf("[location_provider] VM%d x=%d y=%d  dx=%d dy=%d  jiffies=%llu\n",
               vm_id, x, y, dx, dy, (unsigned long long)now_jiffy);
        fflush(stdout);
    }

    remove(path_final);
    remove(path_tmp);

    printf("[location_provider] VM%d encerrado\n", vm_id);
    return 0;
}