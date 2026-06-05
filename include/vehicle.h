    #pragma once

#include "nic.h"
#include "protocol.h"
#include "component.h"
#include "engine_shm.h"
#include "engine_socket.h"
#include "nic_shm.h"
#include "nic_socket.h"
#include <string>
#include <vector>
#include <memory>

// ── Vehicle ───────────────────────────────────────────────────────────────────
// Representa uma VM (veículo autônomo).
// Possui uma NIC + Protocol e cria Components (processos POSIX).
class Vehicle {
public:
    typedef NIC_Socket<Engine_Socket>          ExternalNIC;
    typedef NIC_Shm<Engine_Shm>                InternalNIC;
    typedef Protocol<ExternalNIC, InternalNIC> Protocol_t;
    typedef Communicator<Protocol_t>           Communicator_t;
    typedef Component<Protocol_t>              Component_t;

    explicit Vehicle(Component_t * gateway)
    {
        _mac = gateway->local_mac();
        _vm_id = (int)_mac.bytes[4];
        _name = "Vehicle " + std::to_string(_vm_id);  
        _components.push_back(gateway);
    }


    int             vm_id()              const { return _vm_id; }
    const Ethernet::Address & mac()      const { return _mac; }

    ~Vehicle() {
        for (auto * c : _components) delete c;
    }

    void add_component(Component_t * c) {
        _components.push_back(c);
    }

private:
    std::string       _name;
    Ethernet::Address _mac;
    int               _vm_id;
    std::vector<Component_t*> _components;
};