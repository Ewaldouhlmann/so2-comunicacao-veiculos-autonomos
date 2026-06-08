#pragma once

#include "nic.h"
#include "../../app/spatial.h"
#include <thread>
#include <atomic>

template <typename EngineT>
class NIC_Shm : public NIC, 
                private EngineT
{
public:
    typedef NIC::Buffer_t   Buffer_t;
    typedef NIC::Address    Address;

    NIC_Shm(const std::string & shm_path, uint16_t port, bool is_gateway)
        : _is_gateway(is_gateway), EngineT(shm_path, port, is_gateway) 
    {
        Ethernet::address(EngineT::mac());

        _running = true;
        _rx_thread = std::thread([this]() {
            while (_running) {
                _handle_rx();
            }
        });
    }

    ~NIC_Shm() {
        _running = false;
        EngineT::wake_up();
        if (_rx_thread.joinable())
            _rx_thread.join();
    }

    int send(Buffer_t * buf) {
        if (!buf) return -1;

        unsigned int size = buf->data().size();
        int r = EngineT::send(buf->data(), size);

        if (r > 0) {
            _statistics.tx_packets++;
            _statistics.tx_bytes += size;
        }

        buf->clear();
        return r;
    }

    bool is_mine(Buffer_t * buf) const {
        return EngineT::is_mine(buf);
    }

    Address address() const { 
        return Ethernet::address(); 
    }

protected:
    Buffer_t * get_free_buffer() override {
        return EngineT::get_free_buffer();
    }

private:
    void _handle_rx() {
        Ethernet::Frame temporary_frame;
        int n = EngineT::receive(temporary_frame);
        if (n <= 0) return;

        const Address & dst = temporary_frame.dst();
        const Address & src = temporary_frame.src();

        if (dst != Address::BROADCAST() && dst != Ethernet::address() && !_is_gateway) return;
        

        // printf("NIC_Shm::_handle_rx: dst=%02X:%02X:%02X:%02X:%02X:%02X src=%02X:%02X:%02X:%02X:%02X:%02X proto=0x%04X payload_size=%d\n",
        //        dst.bytes[0], dst.bytes[1], dst.bytes[2],
        //        dst.bytes[3], dst.bytes[4], dst.bytes[5],
        //        src.bytes[0], src.bytes[1], src.bytes[2],
        //        src.bytes[3], src.bytes[4], src.bytes[5],
        //        temporary_frame.protocol(), n);

        Buffer_t * buf = get_free_buffer();
        if (!buf) return;

        std::memcpy(&buf->data(), &temporary_frame, sizeof(Ethernet::Frame));
        buf->data().size(static_cast<uint16_t>(n + 14));
        buf->use();

        this->_statistics.rx_packets++;
        this->_statistics.rx_bytes += n;

        if (!this->notify(buf->data().protocol(), buf))
            buf->clear();
    }

    bool _is_gateway;
    std::thread _rx_thread;
    std::atomic<bool> _running{false};
};