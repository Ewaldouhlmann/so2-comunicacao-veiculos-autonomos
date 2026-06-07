#pragma once

#include "ethernet.h"
#include "../core/buffer.h"
#include "../core/observer.h"
#include "../core/traits.h"

struct Statistics {
    unsigned int tx_packets = 0;
    unsigned int tx_bytes   = 0;
    unsigned int rx_packets = 0;
    unsigned int rx_bytes   = 0;
};

class NIC :
    public Ethernet,
    public Conditionally_Data_Observed<Buffer<Ethernet::Frame>, Ethernet::Protocol>
{
public:
    static const unsigned int BUFFER_SIZE =
        Traits<NIC_Base>::SEND_BUFFERS + Traits<NIC_Base>::RECEIVE_BUFFERS;

    typedef Ethernet::Address  Address;
    typedef Ethernet::Protocol Protocol_Number;
    typedef Buffer<Ethernet::Frame> Buffer_t;

    Buffer_t * alloc(const Address & dst, const Address & src, Protocol_Number prot, unsigned int size)
    {
        if (size > Ethernet::MTU) return nullptr;

        Buffer_t * buf = get_free_buffer();
        if (!buf) return nullptr;

        buf->data().dst(dst);
        buf->data().src(src);
        buf->data().protocol(prot);
        buf->data().size(static_cast<uint16_t>(size));
        buf->use();

        return buf;
    }

    void free(Buffer_t * buf) {
        if (buf) buf->clear();
    }

    const Statistics & statistics() const { return _statistics; }

protected:
    virtual Buffer_t * get_free_buffer() = 0;

    Statistics _statistics;
};