#pragma once
#include "../network/ethernet.h"
#include "../time/clock_manager.h"
#include "../../app/spatial.h"
#include <cstdint>


/**
 * Message — Transport layer message format.
 * 
 * Spec (Etapa 3): M = {address, timestamp, payload}
 *   - address: Source MAC address (Ethernet::Address)
 *   - timestamp: Message timestamp in microseconds (uint64_t)
 *   - payload: Message data (void*, variable size up to MAX_SIZE)
 */

static const unsigned int ORIGIN_SIZE     = sizeof(Origin);    // 14
static const unsigned int TIMESTAMP_SIZE  = sizeof(uint64_t);  // 8
static const unsigned int MSG_HEADER_SIZE = ORIGIN_SIZE + TIMESTAMP_SIZE; // 22

 class Message {
public:

    static const unsigned int MAX_SIZE = Ethernet::MTU - MSG_HEADER_SIZE;  // 8 + 14 bytes reserved for timestamp and origin
    
    Message() : _size(0), _timestamp_us(0) {
        _src_mac = Ethernet::Address::BROADCAST();  // Default broadcast
        memset(&_origin, 0, sizeof(_origin));
    }
    Message(const void * data, unsigned int size);
    
    void *       data();
    const void * data() const;
    unsigned int size() const;
    void         set_size(unsigned int size) { _size = size; }

    // Timestamp (microseconds since epoch)
    void         set_timestamp() {_timestamp_us = static_cast<long long>(ClockManager::instance().now_us());}
    void         set_timestamp(long long ts_us) { _timestamp_us = ts_us; }
    long long    timestamp() const { return _timestamp_us; }

    // Origin
    const Origin& origin() const { return _origin; }
    void set_origin(const Origin& o) { _origin = o; }
    
    // Source MAC address (destination for receive, origin for send)
    const Ethernet::Address& src_mac() const { return _src_mac; }
    void set_src_mac(const Ethernet::Address& mac) { _src_mac = mac; }
    
private:
    uint8_t      _data[MAX_SIZE];
    unsigned int _size;
    long long    _timestamp_us;
    Origin       _origin;   // Message origin (position and MAC)
    Ethernet::Address _src_mac;  // Source MAC (part of message envelope)
};