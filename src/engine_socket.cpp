#include "../lib/network/engine_socket.h"
#include <signal.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <net/if.h>
#include <linux/if_packet.h>
#include <netinet/ether.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstring>
#include <cerrno>

Engine_Socket::Engine_Socket(const std::string & iface) : _fd(-1), _ifindex(0) {
    sem_init(&_free_sem, 0, POOL_SIZE);   // F3: backpressure — POOL_SIZE buffers livres inicialmente
    _open(iface);
}

Engine_Socket::~Engine_Socket() {
    _close();
    sem_destroy(&_free_sem);
}

int Engine_Socket::fd() const { 
    return _fd; 
}

void Engine_Socket::_open(const std::string & iface) {
    _fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (_fd < 0) { perror("socket(AF_PACKET)"); return; }

    struct ifreq ifr;
    std::memset(&ifr, 0, sizeof(ifr));
    std::strncpy(ifr.ifr_name, iface.c_str(), IFNAMSIZ - 1);

    if (ioctl(_fd, SIOCGIFINDEX, &ifr) < 0) {
        perror("ioctl(SIOCGIFINDEX)"); _close(); return;
    }
    _ifindex = ifr.ifr_ifindex;

    if (ioctl(_fd, SIOCGIFHWADDR, &ifr) < 0) {
        perror("ioctl(SIOCGIFHWADDR)"); _close(); return;
    }
    std::memcpy(_mac.bytes, ifr.ifr_hwaddr.sa_data, 6);

    struct sockaddr_ll sll;
    std::memset(&sll, 0, sizeof(sll));
    sll.sll_family   = AF_PACKET;
    sll.sll_ifindex  = _ifindex;
    sll.sll_protocol = htons(ETH_P_ALL);

    if (bind(_fd, (struct sockaddr*)&sll, sizeof(sll)) < 0) {
        perror("bind(AF_PACKET)"); _close(); return;
    }

    fcntl(_fd, F_SETOWN, getpid());
    int flags = fcntl(_fd, F_GETFL, 0);
    fcntl(_fd, F_SETFL, flags | O_ASYNC | O_NONBLOCK);
}

void Engine_Socket::_close() {
    if (_fd >= 0) { ::close(_fd); _fd = -1; }
}

int Engine_Socket::send(const Ethernet::Frame & frame, unsigned int payload_size) {
    if (_fd < 0) return -1;

    unsigned int pkt_len = 14 + payload_size;
    if (pkt_len > 1514) return -1;

    unsigned char buf[1514];
    std::memcpy(buf,      frame.dst().bytes, 6);
    std::memcpy(buf + 6,  frame.src().bytes, 6);
    // printf("Engine_Socket::send: dst=%02X:%02X:%02X:%02X:%02X:%02X src=%02X:%02X:%02X:%02X:%02X:%02X proto=0x%04X payload_size=%u\n",
    //        frame.dst().bytes[0], frame.dst().bytes[1], frame.dst().bytes[2],
    //        frame.dst().bytes[3], frame.dst().bytes[4], frame.dst().bytes[5],
    //        frame.src().bytes[0], frame.src().bytes[1], frame.src().bytes[2],
    //        frame.src().bytes[3], frame.src().bytes[4], frame.src().bytes[5],
    //        frame.protocol(), payload_size);
    uint16_t type = htons(frame.protocol());
    std::memcpy(buf + 12, &type, 2);
    std::memcpy(buf + 14, frame.payload(), payload_size);

    struct sockaddr_ll sll;
    std::memset(&sll, 0, sizeof(sll));
    sll.sll_family  = AF_PACKET;
    sll.sll_ifindex = _ifindex;

    ssize_t sent = sendto(_fd, buf, pkt_len, 0,
                          (struct sockaddr*)&sll, sizeof(sll));
    return (sent == (ssize_t)pkt_len) ? (int)sent : -1;
}

int Engine_Socket::receive(Ethernet::Frame & frame) {
    ssize_t r = ::recv(_fd, frame.payload(), Ethernet::MTU, MSG_DONTWAIT);
    if (r < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -1;
    }
    if ((size_t)r < 14) return 0;
    
    
    Ethernet::Address dst_addr, src_addr;
    std::memcpy(dst_addr.bytes, frame.payload() + 0, 6);
    std::memcpy(src_addr.bytes, frame.payload() + 6, 6);
    

    // Filtra loopback
    if (std::memcmp(src_addr.bytes, _mac.bytes, 6) == 0)
        return 0;
    // printf("Engine_Socket::receive: dst=%02X:%02X:%02X:%02X:%02X:%02X src=%02X:%02X:%02X:%02X:%02X:%02X proto=0x%04X payload_size=%zd\n",
    //        dst_addr.bytes[0], dst_addr.bytes[1], dst_addr.bytes[2],
    //        dst_addr.bytes[3], dst_addr.bytes[4], dst_addr.bytes[5],
    //        src_addr.bytes[0], src_addr.bytes[1], src_addr.bytes[2],
    //        src_addr.bytes[3], src_addr.bytes[4], src_addr.bytes[5],
    //        ntohs(*(uint16_t*)(frame.payload() + 12)), r - 14);
    frame.dst(dst_addr);
    frame.src(src_addr);

    uint16_t etype;
    std::memcpy(&etype, frame.payload() + 12, 2);
    frame.protocol(ntohs(etype));

    unsigned int payload_len = (unsigned int)(r - 14);
    if (payload_len > Ethernet::MTU) payload_len = Ethernet::MTU;
    std::memcpy(frame.payload(), frame.payload() + 14, payload_len);
    frame.size((uint16_t)payload_len);

    return (int)payload_len;
}