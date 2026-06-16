#pragma once
#include "pubsub.h"
#include "spatial.h"
#include "vehicle.h"
#include <atomic>
#include <thread>
#include <chrono>
#include <functional>
#include <mutex>
#include <map>
#include <string>
#include <cstdio>
#include <cstring>

// ── SmartData ─────────────────────────────────────────────────────────────────
//
// Abstração publish-subscribe sobre o Communicator existente.
//
// PRODUCER — recebe Interests do tipo registrado, rastreia consumers por MAC
//            (deduplica reenvios do mesmo consumer), dispara thread periódica
//            única e envia Responses em broadcast com o menor período pedido.
//
//   SmartData sd(TEDSType::POSITION, SmartData::Role::PRODUCER, comm);
//   sd.set_producer([]() {
//       ResponseMsg r{}; response_set_position(r, x, y); return r;
//   });
//   sd.start();
//
// CONSUMER — envia Interest em broadcast, coleta Responses via get().
//
//   SmartData sd(TEDSType::POSITION, SmartData::Role::CONSUMER, comm);
//   sd.subscribe(1'000'000);  // quer respostas a cada 1s
//   ResponseMsg r;
//   while (sd.get(r, 3000)) { /* usa r */ }
//
// Nota: usa o mesmo Communicator (porta 5000) que o resto da aplicação.
// Interest e Response são distinguidos pelos primeiros 4 bytes do payload
// (TEDSType): se o tamanho bater com InterestMsg → Interest; se bater com
// ResponseMsg → Response.

class SmartData {
public:
    enum class Role { PRODUCER, CONSUMER };

    SmartData(TEDSType type, Role role, Vehicle::Communicator_t& comm)
        : _type(type), _role(role), _comm(comm) {}

    ~SmartData() { stop(); }

    // ── PRODUCER API ──────────────────────────────────────────────────────────

    // Callback que gera o valor atual — chamado a cada período
    void set_producer(std::function<ResponseMsg()> fn) { _producer_fn = fn; }

    // Inicia escuta de Interests
    void start() {
        _running = true;
        _listen_thread = std::thread(&SmartData::_listen_loop, this);
    }

    // ── CONSUMER API ─────────────────────────────────────────────────────────

    // Envia Interest e começa a coletar Responses
    void subscribe(uint64_t period_us) {
        _period_us = period_us;
        _running   = true;
        _send_interest();
        _listen_thread = std::thread(&SmartData::_listen_loop, this);
    }

    // Bloqueia até receber uma Response ou timeout (ms). Retorna false se timeout.
    bool get(ResponseMsg& out, int timeout_ms = 2000) {
        auto deadline = std::chrono::steady_clock::now()
                      + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> lk(_mu);
                if (_has_response) {
                    out = _last_response;
                    _has_response = false;
                    return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    void stop() {
        // CONSUMER avisa os PRODUCERs antes de encerrar
        if (_role == Role::CONSUMER && _running)
            _send_cancel();
        _running = false;
        _active_period_us = 0;
        if (_listen_thread.joinable())   _listen_thread.join();
        if (_response_thread.joinable()) _response_thread.join();
    }

private:
    TEDSType                     _type;
    Role                         _role;
    Vehicle::Communicator_t&     _comm;
    std::function<ResponseMsg()> _producer_fn;
    uint64_t                     _period_us{1'000'000};

    std::atomic<bool>     _running{false};
    std::atomic<uint64_t> _active_period_us{0};
    std::thread           _listen_thread;
    std::thread           _response_thread;

    std::mutex  _mu;
    ResponseMsg _last_response{};
    bool        _has_response{false};

    // ── Rastreamento de consumers (PRODUCER only) ─────────────────────────────
    // Chave: string MAC ("02:00:00:00:0a:00")
    struct ConsumerState {
        uint64_t period_us;
        std::chrono::steady_clock::time_point last_seen;
    };
    std::mutex                          _consumers_mu;
    std::map<std::string, ConsumerState> _consumers;

    int _vm_id() const { return (int)_comm.address().bytes[4]; }

    // ── Helpers de MAC ────────────────────────────────────────────────────────
    static std::string _mac_key(const Ethernet::Address& addr) {
        char buf[18];
        snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x",
                 addr.bytes[0], addr.bytes[1], addr.bytes[2],
                 addr.bytes[3], addr.bytes[4], addr.bytes[5]);
        return buf;
    }

    // ── Envio de Interest ─────────────────────────────────────────────────────
    void _send_interest() {
        InterestMsg im{};
        im.type   = static_cast<uint32_t>(_type);
        im.period = _period_us;

        Message msg(&im, sizeof(im));
        msg.set_timestamp();
        Origin self{};
        memcpy(self.mac, _comm.address().bytes, 6);
        LocationManager::read(&self.x, &self.y);
        msg.set_origin(self);
        _comm.send(&msg);

        printf("[SmartData CONSUMER VM%d] Interest type=%s period=%llu us\n",
               _vm_id(), teds_type_name(_type),
               (unsigned long long)_period_us);
        fflush(stdout);
    }

    // ── Envio de Cancel ───────────────────────────────────────────────────────
    // Igual ao Interest mas com period=0 — sinaliza ao PRODUCER para remover
    // este consumer do mapa e parar de enviar Responses para ele.
    void _send_cancel() {
        CancelMsg cm{};
        cm.type   = static_cast<uint32_t>(_type);
        cm.period = 0;  // período zero = cancelamento

        Message msg(&cm, sizeof(cm));
        msg.set_timestamp();
        Origin self{};
        memcpy(self.mac, _comm.address().bytes, 6);
        LocationManager::read(&self.x, &self.y);
        msg.set_origin(self);
        _comm.send(&msg);

        printf("[SmartData CONSUMER VM%d] Cancel type=%s enviado\n",
               _vm_id(), teds_type_name(_type));
        fflush(stdout);
    }

    // ── Envio de Response ─────────────────────────────────────────────────────
    void _send_response() {
        if (!_producer_fn) return;
        ResponseMsg rm = _producer_fn();

        Message msg(&rm, sizeof(rm));
        msg.set_timestamp();
        Origin self{};
        memcpy(self.mac, _comm.address().bytes, 6);
        LocationManager::read(&self.x, &self.y);
        msg.set_origin(self);
        _comm.send(&msg);

        printf("[SmartData PRODUCER VM%d] Response type=%s\n",
               _vm_id(), teds_type_name(_type));
        fflush(stdout);
    }

    // ── Loop de escuta (roda em _listen_thread) ───────────────────────────────
    void _listen_loop() {
        while (_running) {
            Message msg;
            Ethernet::Address src_mac;
            if (_comm.receive(&src_mac, &msg) <= 0) continue;
            if (src_mac.bytes[4] == _comm.address().bytes[4]) continue; // próprio
            if (msg.size() < sizeof(InterestMsg)) continue;

            uint32_t type_raw;
            memcpy(&type_raw, msg.data(), 4);
            if (type_raw != static_cast<uint32_t>(_type)) continue; // outro tipo

            if (_role == Role::PRODUCER && msg.size() == sizeof(InterestMsg)) {
                const InterestMsg* im = static_cast<const InterestMsg*>(msg.data());
                uint64_t period = im->period;
                std::string key = _mac_key(src_mac);

                // ── Cancel: period==0 ─────────────────────────────────────────
                if (period == 0) {
                    std::lock_guard<std::mutex> lk(_consumers_mu);
                    if (_consumers.erase(key)) {
                        printf("[SmartData PRODUCER VM%d] Cancel de VM%d"
                               " — removido (consumers restantes: %zu)\n",
                               _vm_id(), (int)src_mac.bytes[4], _consumers.size());
                        // Recalcula período mínimo; se vazio, para respostas
                        uint64_t min_p = 0;
                        for (auto& [k, s] : _consumers)
                            if (!min_p || s.period_us < min_p) min_p = s.period_us;
                        _active_period_us.store(min_p); // 0 = para _response_loop
                    }
                    fflush(stdout);
                    continue;
                }

                // ── Interest normal: period>0 ─────────────────────────────────
                {
                    std::lock_guard<std::mutex> lk(_consumers_mu);

                    auto it = _consumers.find(key);
                    bool is_new = (it == _consumers.end());

                    // Dedup: mesmo consumer, mesmo período, visto recentemente
                    if (!is_new && it->second.period_us == period) {
                        it->second.last_seen = std::chrono::steady_clock::now();
                        printf("[SmartData PRODUCER VM%d] Interest DUPLICADO de VM%d"
                               " (period=%llu us) — apenas renova TTL\n",
                               _vm_id(), (int)src_mac.bytes[4],
                               (unsigned long long)period);
                        fflush(stdout);
                        continue;
                    }

                    _consumers[key] = { period, std::chrono::steady_clock::now() };

                    printf("[SmartData PRODUCER VM%d] Interest %s de VM%d"
                           " period=%llu us (total consumers: %zu)\n",
                           _vm_id(),
                           is_new ? "NOVO" : "ATUALIZADO",
                           (int)src_mac.bytes[4],
                           (unsigned long long)period,
                           _consumers.size());
                    fflush(stdout);

                    // Recalcula período mínimo entre todos os consumers
                    uint64_t min_period = period;
                    for (auto& [k, s] : _consumers)
                        if (s.period_us < min_period) min_period = s.period_us;
                    _active_period_us.store(min_period);
                }

                // Garante que a thread de resposta está rodando (cria apenas uma vez)
                if (!_response_thread.joinable())
                    _response_thread = std::thread(&SmartData::_response_loop, this);

            } else if (_role == Role::CONSUMER && msg.size() == sizeof(ResponseMsg)) {
                // Recebeu Response
                const ResponseMsg* rm = static_cast<const ResponseMsg*>(msg.data());
                printf("[SmartData CONSUMER VM%d] Response de VM%d type=%s\n",
                       _vm_id(), (int)src_mac.bytes[4], teds_type_name(rm->type));
                fflush(stdout);

                std::lock_guard<std::mutex> lk(_mu);
                _last_response = *rm;
                _has_response  = true;
            }
        }
    }

    // ── Loop de resposta periódica (roda em _response_thread) ────────────────
    void _response_loop() {
        printf("[SmartData PRODUCER VM%d] iniciando respostas periodicas\n", _vm_id());
        fflush(stdout);

        while (_running && _active_period_us.load() > 0) {
            _send_response();

            auto period = std::chrono::microseconds(_active_period_us.load());
            std::this_thread::sleep_for(period);

            // ── Expiração por TTL (fallback para quando Cancel não chega) ────
            // Remove consumers que não renovaram o Interest em 3 × período.
            // Isso cobre o caso em que o veículo mudou de quadrante e o NIC
            // filtrou tanto o Cancel quanto os Interests futuros.
            {
                std::lock_guard<std::mutex> lk(_consumers_mu);
                auto now = std::chrono::steady_clock::now();
                for (auto it = _consumers.begin(); it != _consumers.end(); ) {
                    auto ttl = std::chrono::microseconds(it->second.period_us * 3);
                    if (now - it->second.last_seen > ttl) {
                        printf("[SmartData PRODUCER VM%d] TTL expirado para consumer"
                               " %s — removido\n",
                               _vm_id(), it->first.c_str());
                        fflush(stdout);
                        it = _consumers.erase(it);
                    } else {
                        ++it;
                    }
                }
                // Recalcula período mínimo após remoções
                uint64_t min_p = 0;
                for (auto& [k, s] : _consumers)
                    if (!min_p || s.period_us < min_p) min_p = s.period_us;
                _active_period_us.store(min_p); // 0 se mapa vazio → para o loop
            }
        }

        printf("[SmartData PRODUCER VM%d] respostas encerradas"
               " (sem consumers ativos)\n", _vm_id());
        fflush(stdout);
    }
};