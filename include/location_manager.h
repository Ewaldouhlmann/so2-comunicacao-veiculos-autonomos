#pragma once

#include <cstdint>

// ── LocationManager ──────────────────────────────────────────────────────────
//
// Lê as coordenadas espaciais da VM a partir de /proc/so2_location,
// interface exposta pelo módulo de kernel so2_location.ko.
//
// DESIGN (P4 corrigido):
//   Antes: daemon userspace calculava posição lendo /proc/uptime.
//   Agora: módulo de kernel (so2_location.ko) mantém a posição usando
//          get_jiffies_64() e timer_list. Este arquivo só lê o resultado.
//
//   O módulo deve ser carregado antes do app:
//     insmod /lib/modules/so2_location.ko vm_id=<N>
//   O script /so2_start.sh faz isso automaticamente.
//
// API pública (inalterada — app.cpp não precisa mudar):
//   read(vm_id, &x, &y)  → lê posição atual de /proc/so2_location
//                           retorna false se módulo não estiver carregado

class LocationManager {
public:
    // Lê a posição atual de /proc/so2_location (escrita pelo módulo de kernel).
    // Retorna false se o módulo não estiver carregado.
    // x=0, y=0 indica posição desconhecida.
    // O parâmetro vm_id é mantido por compatibilidade — o módulo já sabe
    // seu próprio vm_id (passado como parâmetro na carga).
    static bool read(int vm_id, int32_t* x, int32_t* y);
};