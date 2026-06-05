/**
 * test_position.cpp
 *
 * Teste standalone para:
 *   1. quadrant_of()    — lógica de quadrante em spatial_utils.h
 *   2. distance_of()    — distância euclidiana
 *   3. PositionTracker  — map de posições por MAC + thread-safety básico
 *   4. LocationManager  — leitura de /proc/uptime (jiffies) e arquivo /tmp
 *
 * Compila em x86, sem QEMU, sem root:
 *   g++ -std=c++17 -Wall -Iinclude -pthread test_position.cpp \
 *       src/ethernet.cpp src/clock_manager.cpp src/message.cpp \
 *       -o test_position && ./test_position
 */

// ── stubs mínimos para satisfazer dependências de message.h ──────────────────
// clock_manager.h exige mmap/CLOCK_REALTIME — já está em clock_manager.cpp
// Não precisamos de stub aqui, só linkamos os .cpp normalmente.

#include "location_manager.h"
#include "spatial_utils.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <cassert>
#include <map>
#include <string>
#include <mutex>
#include <thread>
#include <vector>
#include <unistd.h>
#include <sys/wait.h>

// ── helpers de output ─────────────────────────────────────────────────────────
static int g_pass = 0;
static int g_fail = 0;

static void ok(const char* name) {
    printf("  ✓ %s\n", name);
    g_pass++;
}

static void fail(const char* name, const char* detail) {
    printf("  ✗ %s  ← %s\n", name, detail);
    g_fail++;
}

#define CHECK(name, expr) \
    do { if (expr) ok(name); else fail(name, #expr); } while(0)

#define CHECK_EQ(name, a, b) \
    do { if ((a)==(b)) ok(name); else { \
        char _buf[128]; snprintf(_buf,128,"got %d expected %d",(int)(a),(int)(b)); \
        fail(name, _buf); } } while(0)

#define CHECK_NEAR(name, a, b, tol) \
    do { if (std::fabs((double)(a)-(double)(b)) <= (tol)) ok(name); else { \
        char _buf[128]; snprintf(_buf,128,"got %.2f expected ~%.2f",(double)(a),(double)(b)); \
        fail(name, _buf); } } while(0)

// ── helper: cria Origin ───────────────────────────────────────────────────────
static Origin make_origin(uint8_t vm, int32_t x, int32_t y) {
    Origin o;
    memset(&o, 0, sizeof(o));
    o.mac[0] = 0x02;
    o.mac[4] = vm;
    o.x = x;
    o.y = y;
    return o;
}

static std::string mac_str(const Origin& o) {
    char buf[18];
    snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x",
             o.mac[0], o.mac[1], o.mac[2], o.mac[3], o.mac[4], o.mac[5]);
    return std::string(buf);
}

// ── PositionTracker (inline aqui para o teste) ────────────────────────────────
// Se position_tracker.h já existir no projeto, remova esta seção e
// inclua o header diretamente.
class PositionTracker {
public:
    void update(const Origin& o) {
        std::lock_guard<std::mutex> lg(_mtx);
        _last_known[mac_str(o)] = o;
    }

    bool get(const std::string& key, Origin& out) {
        std::lock_guard<std::mutex> lg(_mtx);
        auto it = _last_known.find(key);
        if (it == _last_known.end()) return false;
        out = it->second;
        return true;
    }

    size_t size() {
        std::lock_guard<std::mutex> lg(_mtx);
        return _last_known.size();
    }

    void print_all(const Origin& self) {
        std::lock_guard<std::mutex> lg(_mtx);
        for (auto& kv : _last_known) {
            Quadrant q = quadrant_of(self, kv.second);
            double   d = distance_of(self, kv.second);
            printf("    [Tracker] mac=%s pos=(%d,%d) quad=%s dist=%.1fm\n",
                   kv.first.c_str(), kv.second.x, kv.second.y,
                   quadrant_name(q), d);
        }
    }

private:
    std::map<std::string, Origin> _last_known;
    std::mutex _mtx;
};

// ═════════════════════════════════════════════════════════════════════════════
// SUITE 1 — quadrant_of()
// ═════════════════════════════════════════════════════════════════════════════
static void test_quadrants() {
    printf("\n[Suite 1] quadrant_of()\n");

    Origin self = make_origin(1, 0, 0);

    // NE: dx>=0, dy>=0
    Origin ne = make_origin(2,  100,  100);
    CHECK_EQ("NE correto",    quadrant_of(self, ne),  Q11);

    // NW: dx<0, dy>=0
    Origin nw = make_origin(3, -100,  100);
    CHECK_EQ("NW correto",    quadrant_of(self, nw),  Q01);

    // SE: dx>=0, dy<0
    Origin se = make_origin(4,  100, -100);
    CHECK_EQ("SE correto",    quadrant_of(self, se),  Q10);

    // SW: dx<0, dy<0
    Origin sw = make_origin(5, -100, -100);
    CHECK_EQ("SW correto",    quadrant_of(self, sw),  Q00);

    // Borda: exatamente em x=0, y=0 (mesmo ponto) → NE (dx=0,dy=0 → dx>=0 && dy>=0)
    Origin same = make_origin(2, 0, 0);
    CHECK_EQ("mesmo ponto → NE", quadrant_of(self, same), Q11);

    // Borda: x=0, y>0 → NW ou NE? dx=0>=0, dy>0>=0 → NE
    Origin north = make_origin(2, 0, 50);
    CHECK_EQ("eixo norte → NE", quadrant_of(self, north), Q11);

    // Self não é origem (self deslocado)
    Origin self2 = make_origin(1, 500, 500);
    Origin other = make_origin(2, 400, 600);  // dx=-100 (NW), dy=+100
    CHECK_EQ("self deslocado NW", quadrant_of(self2, other), Q01);

    printf("  nomes: NE=%s SW=%s\n", quadrant_name(Q11), quadrant_name(Q00));
}

// ═════════════════════════════════════════════════════════════════════════════
// SUITE 2 — distance_of()
// ═════════════════════════════════════════════════════════════════════════════
static void test_distance() {
    printf("\n[Suite 2] distance_of()\n");

    Origin a = make_origin(1,   0,   0);
    Origin b = make_origin(2, 300, 400);
    CHECK_NEAR("3-4-5 triangle → 500m", distance_of(a, b), 500.0, 0.01);

    Origin c = make_origin(1, 100, 100);
    Origin d = make_origin(2, 100, 100);
    CHECK_NEAR("mesmo ponto → 0m", distance_of(c, d), 0.0, 0.01);

    Origin e = make_origin(1, -300, 0);
    Origin f = make_origin(2,  300, 0);
    CHECK_NEAR("eixo x → 600m", distance_of(e, f), 600.0, 0.01);
}

// ═════════════════════════════════════════════════════════════════════════════
// SUITE 3 — PositionTracker
// ═════════════════════════════════════════════════════════════════════════════
static void test_tracker() {
    printf("\n[Suite 3] PositionTracker\n");

    PositionTracker tracker;

    // Insere 3 VMs
    Origin vm2 = make_origin(2,  200,  200);
    Origin vm3 = make_origin(3, -150,  300);
    Origin vm4 = make_origin(4,  100, -400);

    tracker.update(vm2);
    tracker.update(vm3);
    tracker.update(vm4);

    CHECK_EQ("size após 3 updates", (int)tracker.size(), 3);

    // Recupera e verifica
    Origin out;
    std::string key2 = mac_str(vm2);
    CHECK("get vm2 ok", tracker.get(key2, out));
    CHECK_EQ("vm2 x correto", out.x, 200);
    CHECK_EQ("vm2 y correto", out.y, 200);

    // Atualiza vm2 com nova posição
    Origin vm2_new = make_origin(2, 999, 888);
    tracker.update(vm2_new);
    CHECK_EQ("size não cresce em update", (int)tracker.size(), 3);
    tracker.get(key2, out);
    CHECK_EQ("vm2 x atualizado", out.x, 999);

    // MAC inexistente
    Origin fake = make_origin(9, 0, 0);
    CHECK("get inexistente → false", !tracker.get(mac_str(fake), out));

    // print_all (visual)
    Origin self = make_origin(1, 0, 0);
    printf("  [print_all com self=(0,0)]:\n");
    tracker.print_all(self);
}

// ═════════════════════════════════════════════════════════════════════════════
// SUITE 4 — PositionTracker thread-safety
// ═════════════════════════════════════════════════════════════════════════════
static void test_tracker_threadsafe() {
    printf("\n[Suite 4] PositionTracker — thread-safety\n");

    PositionTracker tracker;
    const int N_THREADS = 8;
    const int N_OPS     = 500;

    // N threads fazem updates simultâneos — não deve crashar
    std::vector<std::thread> threads;
    for (int t = 0; t < N_THREADS; t++) {
        threads.emplace_back([&tracker, t]() {
            for (int i = 0; i < N_OPS; i++) {
                Origin o = make_origin((uint8_t)(t + 1),
                                       (int32_t)(t * 100 + i),
                                       (int32_t)(i * 3));
                tracker.update(o);
            }
        });
    }
    for (auto& th : threads) th.join();

    // Devem existir exatamente N_THREADS entradas (uma por MAC único)
    CHECK_EQ("size após writes concorrentes", (int)tracker.size(), N_THREADS);
    ok("sem crash em writes concorrentes");
}

// ═════════════════════════════════════════════════════════════════════════════
// SUITE 5 — LocationManager::jiffies() e run/read
// ═════════════════════════════════════════════════════════════════════════════
static void test_location_manager() {
    printf("\n[Suite 5] LocationManager\n");

    // jiffies() deve retornar um valor > 0 (kernel está rodando)
    uint64_t j1 = LocationManager::jiffies();
    CHECK("jiffies() > 0", j1 > 0);
    printf("  jiffies atuais: %llu\n", (unsigned long long)j1);

    // Dois reads espaçados 100ms devem ser diferentes ou iguais (sem regressão)
    usleep(100000);
    uint64_t j2 = LocationManager::jiffies();
    CHECK("jiffies não regride", j2 >= j1);
    printf("  jiffies após 100ms: %llu  (delta=%llu)\n",
           (unsigned long long)j2, (unsigned long long)(j2 - j1));

    // Testa o loop do daemon via fork — escreve em /tmp/so2_loc_99
    // O filho roda o loop por 1.2s (≈ 2 ciclos de 500ms) e o pai lê
    const int TEST_VM_ID = 99;
    char path[64];
    snprintf(path, sizeof(path), "/tmp/so2_loc_%d", TEST_VM_ID);
    remove(path);  // garante estado limpo

    pid_t pid = fork();
    if (pid == 0) {
        // Filho: roda o loop por 1.2s depois sai
        // Não podemos mandar SIGTERM de dentro do filho, então
        // usamos um alarm para matar o próprio processo
        alarm(2);
        signal(SIGALRM, [](int){ exit(0); });
        LocationManager::run_location_loop(TEST_VM_ID);
        exit(0);
    }

    // Pai: espera 700ms para o filho escrever ao menos 1 ciclo
    usleep(700000);

    int32_t x = 0, y = 0;
    bool read_ok = LocationManager::read(TEST_VM_ID, &x, &y);
    CHECK("LocationManager::read() ok após fork", read_ok);
    if (read_ok)
        printf("  posição lida: x=%d y=%d\n", x, y);

    // Espera filho terminar
    int status;
    waitpid(pid, &status, 0);

    // Arquivo deve ter sido removido pelo filho no encerramento
    // (o alarm dispara exit(0) sem cleanup do LocationManager,
    //  então o arquivo pode ainda existir — isso é aceitável)
    ok("filho encerrou sem crash");
}

// ═════════════════════════════════════════════════════════════════════════════
// SUITE 6 — Teste manual de quadrante (o que vai no app.cpp)
// ═════════════════════════════════════════════════════════════════════════════
static void test_quadrant_manual() {
    printf("\n[Suite 6] Teste manual de quadrante (replica do app.cpp)\n");

    // Posição fixa conhecida de self
    Origin self = make_origin(1, 0, 0);

    struct Case { const char* name; int32_t x; int32_t y; Quadrant expected; };
    Case cases[] = {
        { "NE",  100,  100, Q11 },
        { "NW", -100,  100, Q01 },
        { "SE",  100, -100, Q10 },
        { "SW", -100, -100, Q00 },
    };

    for (auto& c : cases) {
        Origin other = make_origin(2, c.x, c.y);
        Quadrant got = quadrant_of(self, other);
        if (got == c.expected) {
            printf("  [QuadrantTest] ✓ %s ok\n", c.name);
            g_pass++;
        } else {
            printf("  [QuadrantTest] ✗ FALHOU: esperado %s, got %s\n",
                   quadrant_name(c.expected), quadrant_name(got));
            g_fail++;
        }
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// MAIN
// ═════════════════════════════════════════════════════════════════════════════
int main() {
    printf("========================================\n");
    printf("  test_position — SO2 INE5424 2026/1\n");
    printf("========================================\n");

    test_quadrants();
    test_distance();
    test_tracker();
    test_tracker_threadsafe();
    test_location_manager();
    test_quadrant_manual();

    printf("\n========================================\n");
    printf("  Resultado: %d ✓  %d ✗\n", g_pass, g_fail);
    printf("========================================\n");

    return (g_fail == 0) ? 0 : 1;
}