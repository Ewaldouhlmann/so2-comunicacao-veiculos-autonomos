// engine_udp.cpp
#include "engine_udp.h"
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstring>
#include <cstdlib>
#include <cerrno>
#include <cstdio>

// Usa MAC derivado do PID para identificação única no host
Engine_UDP::Engine_UDP(const std::string & /*iface*/, uint16_t port, const std::string & mcast_str)
    : _fd(-1), _fd_send(-1), _port(port)
{
    // MAC virtual baseado em PID (único por processo no host)
    memset(_mac.bytes, 0, 6);
    _mac.bytes[0] = 0x02; // local admin
    pid_t pid = getpid();
    _mac.bytes[2] = (pid >> 24) & 0xFF;
    _mac.bytes[3] = (pid >> 16) & 0xFF;
    _mac.bytes[4] = (pid >>  8) & 0xFF;
    _mac.bytes[5] = (pid      ) & 0xFF;

    struct sockaddr_in * addr = new struct sockaddr_in();
    memset(addr, 0, sizeof(*addr));
    addr->sin_family      = AF_INET;
    addr->sin_port        = htons(port);
    addr->sin_addr.s_addr = inet_addr(mcast_str.c_str());
    _mcast_addr = reinterpret_cast<struct sockaddr *>(addr);

    // Socket de envio
    _fd_send = socket(AF_INET, SOCK_DGRAM, 0);
    int ttl = 4;
    setsockopt(_fd_send, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));

    // Socket de recepção: bind na porta, join multicast
    _fd = socket(AF_INET, SOCK_DGRAM, 0);
    int reuse = 1;
    setsockopt(_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    setsockopt(_fd, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse));

    struct sockaddr_in bind_addr{};
    bind_addr.sin_family      = AF_INET;
    bind_addr.sin_port        = htons(port);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind(_fd, (struct sockaddr *)&bind_addr, sizeof(bind_addr));

    struct ip_mreq mreq{};
    mreq.imr_multiaddr.s_addr = inet_addr(mcast_str.c_str());
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    setsockopt(_fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

    // Non-blocking
    int flags = fcntl(_fd, F_GETFL, 0);
    fcntl(_fd, F_SETFL, flags | O_NONBLOCK);
}

Engine_UDP::~Engine_UDP() {
    if (_fd      >= 0) close(_fd);
    if (_fd_send >= 0) close(_fd_send);
    delete reinterpret_cast<struct sockaddr_in *>(_mcast_addr);
}

int Engine_UDP::send(const Ethernet::Frame & frame, unsigned int payload_size) {
    // Empacota: [6 dst][6 src][2 proto][2 size][payload]
    unsigned int total = 14 + 2 + payload_size; // +2 para _size
    unsigned char buf[2048];
    memcpy(buf,      frame.dst().bytes, 6);
    memcpy(buf + 6,  frame.src().bytes, 6);
    uint16_t p = htons(frame.protocol());
    memcpy(buf + 12, &p, 2);
    uint16_t s = htons(frame.size());
    memcpy(buf + 14, &s, 2);
    memcpy(buf + 16, frame.payload(), payload_size);

    ssize_t r = sendto(_fd_send, buf, total, 0,
                       _mcast_addr, sizeof(struct sockaddr_in));
    return (r > 0) ? (int)payload_size : -1;
}

int Engine_UDP::receive(Ethernet::Frame & frame) {
    unsigned char buf[2048];
    ssize_t r = recv(_fd, buf, sizeof(buf), MSG_DONTWAIT);
    if (r < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -1;
    }
    if (r < 16) return 0; // mínimo: 14 header + 2 size

    Ethernet::Address src_addr;
    memcpy(src_addr.bytes, buf + 6, 6);
    // Descartar loopback (mesmo PID/MAC)
    if (memcmp(src_addr.bytes, _mac.bytes, 6) == 0) return 0;

    Ethernet::Address dst_addr;
    memcpy(dst_addr.bytes, buf, 6);
    frame.dst(dst_addr);
    frame.src(src_addr);

    uint16_t proto;
    memcpy(&proto, buf + 12, 2);
    frame.protocol(ntohs(proto));

    uint16_t size;
    memcpy(&size, buf + 14, 2);
    size = ntohs(size);
    unsigned int payload_len = (unsigned int)(r - 16);
    if (payload_len > Ethernet::MTU) payload_len = Ethernet::MTU;
    memcpy(frame.payload(), buf + 16, payload_len);
    frame.size((uint16_t)payload_len);

    return (int)payload_len;
}