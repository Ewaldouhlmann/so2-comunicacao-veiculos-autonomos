// location_manager.cpp
// INE5424 - Sistemas Operacionais II / 2026-1 — Grupo A6
//
// Lê as coordenadas de /proc/so2_location, exposta pelo módulo de kernel
// so2_location.ko. Nenhuma lógica de simulação existe neste arquivo —
// toda a física de movimento roda no módulo via get_jiffies_64() + timer_list.
//
// MUDANÇA EM RELAÇÃO À ENTREGA P4 ANTERIOR:
//   Antes: run_location_loop() rodava um daemon userspace que lia
//          /proc/uptime e calculava dx/dy em C++ de userspace.
//   Agora: zero daemon, zero /proc/uptime. O módulo de kernel cuida de
//          tudo. Este arquivo tem apenas read().

#include "location_manager.h"
#include <cstdio>

bool LocationManager::read(int /* vm_id */, int32_t* x, int32_t* y)
{
    // /proc/so2_location é escrito pelo módulo so2_location.ko.
    // Formato: "x=<N> y=<N> jiffies=<N> cycle=<N> vm_id=<N>"
    FILE* f = fopen("/proc/so2_location", "r");
    if (!f) {
        *x = 0;
        *y = 0;
        return false;
    }

    int r = fscanf(f, "x=%d y=%d", x, y);
    fclose(f);

    if (r < 2) {
        *x = 0;
        *y = 0;
        return false;
    }

    return true;
}