#pragma once
#include "pubsub.h"
#include "spatial.h"
#include "vehicle.h"
#include <atomic>
#include <thread>
#include <chrono>
#include <functional>
#include <mutex>
#include <cstdio>
#include <cstring>

// ── SmartData ─────────────────────────────────────────────────────────────────
//
// Abstração publish-subscribe sobre o Communicator existente.
//
// PRODUCER — recebe Interests do tipo registrado, dispara thread periódica,
//            envia Responses em broadcast conforme o período pedido.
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

    int _vm_id() const { return (int)_comm.address().bytes[4]; }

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

        printf("[SmartData CONSUMER VM%d] Interest type=0x%08X period=%llu us\n",
               _vm_id(), static_cast<uint32_t>(_type),
               (unsigned long long)_period_us);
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

        printf("[SmartData PRODUCER VM%d] Response type=0x%08X\n",
               _vm_id(), static_cast<uint32_t>(_type));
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
                // Recebeu Interest — (re)inicia resposta periódica
                const InterestMsg* im = static_cast<const InterestMsg*>(msg.data());
                uint64_t period = im->period;
                printf("[SmartData PRODUCER VM%d] Interest de VM%d period=%llu us\n",
                       _vm_id(), (int)src_mac.bytes[4], (unsigned long long)period);
                fflush(stdout);

                _active_period_us.store(period);
                if (!_response_thread.joinable())
                    _response_thread = std::thread(&SmartData::_response_loop, this);

            } else if (_role == Role::CONSUMER && msg.size() == sizeof(ResponseMsg)) {
                // Recebeu Response
                const ResponseMsg* rm = static_cast<const ResponseMsg*>(msg.data());
                printf("[SmartData CONSUMER VM%d] Response de VM%d type=0x%08X\n",
                       _vm_id(), (int)src_mac.bytes[4], rm->type);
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
            std::this_thread::sleep_for(
                std::chrono::microseconds(_active_period_us.load()));
        }

        printf("[SmartData PRODUCER VM%d] respostas encerradas\n", _vm_id());
        fflush(stdout);
    }
};