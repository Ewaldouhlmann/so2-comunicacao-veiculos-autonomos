#pragma once
#include <cstring>
#include <cstdint>

class Ethernet {
public:
    typedef uint16_t Protocol;
    static const unsigned int MTU = 1500;

    struct Address {
        uint8_t bytes[6];
        bool operator==(const Address & o) const { return std::memcmp(bytes, o.bytes, 6) == 0; }
        bool operator!=(const Address & o) const { return !(*this == o); }
        static Address BROADCAST() {
            Address a; std::memset(a.bytes, 0xFF, 6); return a;
        }
    };

    struct Frame {
        Address  _dst;
        Address  _src;
        Protocol _protocol;
        uint16_t _size;
        uint8_t  _payload[MTU];

        const Address & dst()  const { return _dst; }
        const Address & src()  const { return _src; }
        Protocol protocol()    const { return _protocol; }
        uint16_t size()        const { return _size; }
        const uint8_t * payload() const { return _payload; }
        uint8_t *       payload()       { return _payload; }
        void dst(const Address & a)     { _dst = a; }
        void src(const Address & a)     { _src = a; }
        void protocol(Protocol p)       { _protocol = p; }
        void size(uint16_t s)           { _size = s; }
    } __attribute__((packed));

    static const Address & address()        { return _address; }
    static void address(const Address & a)  { _address = a; }

private:
    static Address _address;
};