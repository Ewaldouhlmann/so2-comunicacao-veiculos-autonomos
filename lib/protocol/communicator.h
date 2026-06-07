#pragma once

#include "protocol.h"
#include "message.h"
#include "../../app/spatial.h"
#include "../core/observer.h"

// ── Communicator ──────────────────────────────────────────────────────────────
// Camada de transporte.
//   - Registra-se no Protocol numa porta lógica específica
//   - send()    → repassa para Protocol com porta de origem e destino
//                 NOTA: Timestamp é capturado automaticamente via ClockManager
//   - receive() → bloqueia com timeout de 200 ms por ciclo, permitindo
//                 que a rx_thread da aplicação encerre limpo via _running

template <typename Channel>
class Communicator :
    public Concurrent_Observer<Buffer<Ethernet::Frame>, uint16_t>
{
public:
    typedef uint16_t                Port;
    typedef Ethernet::Address       Address;
    typedef Buffer<Ethernet::Frame> Buffer_t;

    Communicator(Channel * protocol, Port port)
        : _protocol(protocol), _port(port), _filter_enabled(false)
    {
        _protocol->attach(this, _port);
    }

    ~Communicator() {
        _protocol->detach(this, _port);
    }

    // Envia em broadcast para a mesma porta remota
    // Timestamp e MAC de origem são preenchidos no próprio Message.
    int send(Message * msg) {
        Address bcast = Ethernet::Address::BROADCAST();
        msg->set_src_mac(_protocol->address());
        msg->set_timestamp();
        uint64_t timestamp_us = static_cast<uint64_t>(msg->timestamp());
        return _protocol->send(bcast, _port, _port,
                               msg->data(), msg->size(), timestamp_us);
    }

    // Envia para MAC e porta específicos
    // Timestamp e MAC de origem são preenchidos no próprio Message.
    int send(const Address & dst, Port dst_port, Message * msg) {
        msg->set_src_mac(_protocol->address());
        msg->set_timestamp();
        uint64_t timestamp_us = static_cast<uint64_t>(msg->timestamp());
        return _protocol->send(dst, _port, dst_port,
                               msg->data(), msg->size(), timestamp_us);
    }

    int receive(Address * src_mac, Message * msg) {
        while (true) {
            Buffer_t * buf = Concurrent_Observer<Buffer_t, Port>::updated_timed(10);
            if (!buf) return 0;  

            Port src_port = 0;
            uint64_t timestamp = 0;
            Address received_mac;
            Origin origin{};

            int n = _protocol->unmarshal(buf, &received_mac, &src_port,
                                            msg->data(), Message::MAX_SIZE, &timestamp, &origin);

            if (n > 0) {
                msg->set_size(static_cast<unsigned int>(n));
                msg->set_timestamp(timestamp);
                msg->set_origin(origin);
                msg->set_src_mac(received_mac);  // Store src_mac in Message (M = {address, timestamp, payload})
                
                // Also return via out-parameter for backward compatibility
                if (src_mac) *src_mac = received_mac;
            }

            _protocol->free(buf);
            return n;
        }
    }

    Address address() const {
        return _protocol->address(); 
    }

    Port port() const { return _port; }

private:
    Channel *    _protocol;
    Port         _port;
    bool         _filter_enabled;

    // Compara dois endereços Ethernet
    bool _mac_equals(const Address & a, const Address & b) const {
        for (int i = 0; i < 6; i++) {
            if (a.bytes[i] != b.bytes[i]) return false;
        }
        return true;
    }

    // Verifica se é endereço broadcast (FF:FF:FF:FF:FF:FF)
    bool _is_broadcast(const Address & mac) const {
        for (int i = 0; i < 6; i++) {
            if (mac.bytes[i] != 0xFF) return false;
        }
        return true;
    }
};