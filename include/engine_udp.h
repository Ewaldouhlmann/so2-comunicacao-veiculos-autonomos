// engine_udp.h — engine para testes locais sem root
#pragma once
#include "ethernet.h"
#include "buffer.h"
#include <string>
#include <cstdint>

class Engine_UDP {
public:
    explicit Engine_UDP(const std::string & iface = "", uint16_t port = 1234,
                        const std::string & mcast = "230.0.0.1");
    ~Engine_UDP();

    int send(const Ethernet::Frame & frame, unsigned int payload_size);
    int receive(Ethernet::Frame & frame);

    int fd() const { return _fd; }
    const Ethernet::Address & mac() const { return _mac; }

    Buffer<Ethernet::Frame> * get_free_buffer() {
        for (unsigned int i = 0; i < 256; i++)
            if (_buffer[i].empty()) return &_buffer[i];
        return nullptr;
    }

private:
    Buffer<Ethernet::Frame> _buffer[256];
    int               _fd;
    int               _fd_send;
    Ethernet::Address _mac;
    struct sockaddr * _mcast_addr;
    uint16_t          _port;
};