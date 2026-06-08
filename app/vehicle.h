#pragma once
#include "../lib/network/nic.h"
#include "../lib/network/nic_socket.h"
#include "../lib/network/nic_shm.h"
#include "../lib/network/engine_socket.h"
#include "../lib/network/engine_shm.h"
#include "../lib/protocol/protocol.h"
#include "../lib/protocol/communicator.h"
#include "../lib/protocol/message.h"
#include <string>
#include <vector>

template <typename Protocol_T>
class Component {
public:
    typedef uint16_t          Port;
    typedef Ethernet::Address Address;
    typedef Communicator<Protocol_T> Comm_t;

    Component(Comm_t* comm, const std::string& name, Port port)
        : _comm(comm), _name(name), _port(port) {}

    int send(Message* msg)                              { return _comm->send(msg); }
    int send(const Address& dst, Port p, Message* msg)  { return _comm->send(dst, p, msg); }
    int receive(Address* src, Message* msg)             { return _comm->receive(src, msg); }

    Address local_mac() const { return _comm->address(); }
    Port    port()      const { return _port; }
    Comm_t& comm()            { return *_comm; }

private:
    Comm_t*     _comm;
    std::string _name;
    Port        _port;
};

class Vehicle {
public:
    typedef NIC_Socket<Engine_Socket>          ExternalNIC;
    typedef NIC_Shm<Engine_Shm>                InternalNIC;
    typedef Protocol<ExternalNIC, InternalNIC> Protocol_t;
    typedef Communicator<Protocol_t>           Communicator_t;
    typedef Component<Protocol_t>              Component_t;

    explicit Vehicle(Component_t* gw) {
        _mac   = gw->local_mac();
        _vm_id = (int)_mac.bytes[4];
    }
    int                      vm_id() const { return _vm_id; }
    const Ethernet::Address& mac()   const { return _mac; }

private:
    Ethernet::Address _mac;
    int               _vm_id;
};
