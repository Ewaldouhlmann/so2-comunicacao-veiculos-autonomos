#pragma once

#include "communicator.h"
#include "message.h"
#include "protocol.h"
#include <string>
#include <cstdint>

// ── Component ─────────────────────────────────────────────────────────────────
// Representa um processo POSIX dentro de um Vehicle (VM).
// Obtém seu Communicator do Vehicle e se comunica via API.
template <typename Protocol_T>
class Component {
public:
    typedef uint16_t        Port;
    typedef Ethernet::Address Address;
    typedef Communicator<Protocol_T> Comm_t;

    Component(Comm_t * comm, const std::string & name, Port port)
        : _name(name)
        , _port(port)
        , _comm(comm)
    {}

    ~Component() {}

    // send broadcast
    int send(const Message * msg) {
        return _comm.send(msg);
    }

    // send unicast
    int send(const Address & dst, Port dst_port, const Message * msg) {
        return _comm.send(dst, dst_port, msg);
    }

    int receive(Address * src, Message * msg) {
        return _comm.receive(src, msg);
    }

    const std::string & name() const { return _name; }
    Port                port() const { return _port; }
    const Address local_mac() const { return _comm->address(); }

    Comm_t & comm() { return *_comm; }


private:
    std::string _name;
    Port        _port;
    Address     _comm_mac;
    Comm_t *    _comm;
};