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
#include <vector>
#include <algorithm>
#include <string>
#include <cstdio>
#include <cstring>

// ── SmartData ─────────────────────────────────────────────────────────────────
//
// PRODUCER — recebe Interests do tipo registrado, rastreia consumers por MAC,
//            deduplica reenvios do mesmo consumer, dispara _response_thread única.
//
// CONSUMER — envia Interest em broadcast, re-envia a cada period×2 para
//            renovar TTL, coleta Responses via get().
//
// Todos os SmartData de um processo compartilham UM único thread de recepção
// (PubSub bus) para evitar que múltiplos threads compitam pelo mesmo socket e
// percam pacotes de tipos diferentes.

class SmartData {
public:
    enum class Role { PRODUCER, CONSUMER };

    SmartData(TEDSType type, Role role, Vehicle::Communicator_t& comm)
        : _type(type), _role(role), _comm(comm) {}

    ~SmartData() { stop(); }

    // ── PRODUCER API ──────────────────────────────────────────────────────────

    void set_producer(std::function<ResponseMsg()> fn) { _producer_fn = fn; }

    void start() {
        _running = true;
        printf("[SmartData VM%d] %s PRODUCER registered\n",
               _vm_id(), teds_type_name(_type));
        fflush(stdout);
        _bus_attach();
    }

    // ── CONSUMER API ─────────────────────────────────────────────────────────

    // Envia Interest, re-envia a cada period_us×2 para renovar TTL no PRODUCER.
    void subscribe(uint64_t period_us) {
        _period_us = period_us;
        _running   = true;
        printf("[SmartData VM%d] %s CONSUMER registered\n",
               _vm_id(), teds_type_name(_type));
        fflush(stdout);
        _send_interest();
        _resend_thread = std::thread(&SmartData::_resend_loop, this);
        _bus_attach();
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
        if (_role == Role::CONSUMER && _running)
            _send_cancel();
        _running = false;
        _active_period_us = 0;
        _bus_detach();
        if (_resend_thread.joinable())   _resend_thread.join();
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
    std::thread           _response_thread;
    std::thread           _resend_thread;

    std::mutex  _mu;
    ResponseMsg _last_response{};
    bool        _has_response{false};

    struct ConsumerState {
        uint64_t period_us;
        std::chrono::steady_clock::time_point last_seen;
    };
    std::mutex                           _consumers_mu;
    std::map<std::string, ConsumerState> _consumers;

    // ── PubSub bus: um único thread de recepção compartilhado por processo ───
    // Evita que múltiplos _listen_threads compitam pelo mesmo socket e descartem
    // pacotes de outros tipos.
    static inline std::mutex                                    _s_mu{};
    static inline Vehicle::Communicator_t*                      _s_comm{nullptr};
    static inline std::atomic<bool>                             _s_running{false};
    static inline int                                           _s_refcount{0};
    static inline std::map<uint32_t, std::vector<SmartData*>>  _s_handlers{};

    void _bus_attach() {
        std::lock_guard<std::mutex> lk(_s_mu);
        _s_comm = &_comm;
        _s_handlers[static_cast<uint32_t>(_type)].push_back(this);
        _s_refcount++;
        if (!_s_running.exchange(true)) {
            std::thread(&SmartData::_s_recv_loop).detach();
        }
    }

    void _bus_detach() {
        std::lock_guard<std::mutex> lk(_s_mu);
        auto& vec = _s_handlers[static_cast<uint32_t>(_type)];
        vec.erase(std::remove(vec.begin(), vec.end(), this), vec.end());
        if (--_s_refcount == 0)
            _s_running = false;
    }

    // Thread compartilhado: recebe UMA vez e despacha para o handler correto.
    static void _s_recv_loop() {
        while (_s_running) {
            Message msg;
            Ethernet::Address src_mac;
            if (!_s_comm || _s_comm->receive(&src_mac, &msg) <= 0) continue;
            if (msg.size() < 4) continue;

            uint32_t type_raw;
            memcpy(&type_raw, msg.data(), 4);

            std::vector<SmartData*> targets;
            {
                std::lock_guard<std::mutex> lk(_s_mu);
                auto it = _s_handlers.find(type_raw);
                if (it != _s_handlers.end())
                    targets = it->second;  // snapshot — não segura o lock durante dispatch
            }
            for (auto* sd : targets)
                sd->_handle(src_mac, msg);
        }
    }

    int _vm_id() const { return (int)_comm.address().bytes[4]; }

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
    void _send_cancel() {
        CancelMsg cm{};
        cm.type   = static_cast<uint32_t>(_type);
        cm.period = 0;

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

        printf("[SmartData PRODUCER VM%d] %s response sent\n",
               _vm_id(), teds_type_name(_type));
        fflush(stdout);
    }

    // ── Re-envio de Interest (CONSUMER, roda em _resend_thread) ──────────────
    // Re-envia a cada period_us×2 — margem segura contra o TTL de 3×period
    // no PRODUCER. O PRODUCER deduplica esses re-envios sem criar threads extras.
    void _resend_loop() {
        auto next = std::chrono::steady_clock::now()
                  + std::chrono::microseconds(_period_us * 2);
        while (_running) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!_running) break;
            if (std::chrono::steady_clock::now() >= next) {
                _send_interest();
                next = std::chrono::steady_clock::now()
                     + std::chrono::microseconds(_period_us * 2);
            }
        }
    }

    // ── Dispatch de mensagem recebida (chamado pelo bus thread) ──────────────
    void _handle(const Ethernet::Address& src_mac, const Message& msg) {
        if (src_mac.bytes[4] == _comm.address().bytes[4]) return; // próprio
        if (msg.size() < sizeof(InterestMsg)) return;

        if (_role == Role::PRODUCER && msg.size() == sizeof(InterestMsg)) {
            const InterestMsg* im = static_cast<const InterestMsg*>(msg.data());
            uint64_t period = im->period;
            std::string key = _mac_key(src_mac);

            if (period == 0) {
                std::lock_guard<std::mutex> lk(_consumers_mu);
                if (_consumers.erase(key)) {
                    printf("[SmartData PRODUCER VM%d] Interest cancelled from VM%d"
                           " (consumers restantes: %zu)\n",
                           _vm_id(), (int)src_mac.bytes[4], _consumers.size());
                    uint64_t min_p = 0;
                    for (auto& [k, s] : _consumers)
                        if (!min_p || s.period_us < min_p) min_p = s.period_us;
                    _active_period_us.store(min_p);
                }
                fflush(stdout);
                return;
            }

            {
                std::lock_guard<std::mutex> lk(_consumers_mu);

                auto it = _consumers.find(key);
                bool is_new = (it == _consumers.end());

                if (!is_new && it->second.period_us == period) {
                    it->second.last_seen = std::chrono::steady_clock::now();
                    printf("[SmartData PRODUCER VM%d] Interest deduplicated from VM%d"
                           " (type=%s period=%llu us)\n",
                           _vm_id(), (int)src_mac.bytes[4],
                           teds_type_name(_type),
                           (unsigned long long)period);
                    fflush(stdout);
                    return;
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

                uint64_t min_period = period;
                for (auto& [k, s] : _consumers)
                    if (s.period_us < min_period) min_period = s.period_us;
                _active_period_us.store(min_period);
            }

            if (!_response_thread.joinable())
                _response_thread = std::thread(&SmartData::_response_loop, this);

        } else if (_role == Role::CONSUMER && msg.size() == sizeof(ResponseMsg)) {
            const ResponseMsg* rm = static_cast<const ResponseMsg*>(msg.data());
            printf("[SmartData CONSUMER VM%d] Response de VM%d type=%s\n",
                   _vm_id(), (int)src_mac.bytes[4], teds_type_name(rm->type));
            printf("[SmartData CONSUMER VM%d] %s received from VM%d\n",
                   _vm_id(),
                   teds_type_name(static_cast<TEDSType>(rm->type)),
                   (int)src_mac.bytes[4]);
            fflush(stdout);

            std::lock_guard<std::mutex> lk(_mu);
            _last_response = *rm;
            _has_response  = true;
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
                uint64_t min_p = 0;
                for (auto& [k, s] : _consumers)
                    if (!min_p || s.period_us < min_p) min_p = s.period_us;
                _active_period_us.store(min_p);
            }
        }

        printf("[SmartData PRODUCER VM%d] respostas encerradas"
               " (sem consumers ativos)\n", _vm_id());
        fflush(stdout);
    }
};
