#include "../lib/protocol/message.h"
#include <cstring>

Message::Message(const void * data, unsigned int size)
    : _size(size > MAX_SIZE ? MAX_SIZE : size), _timestamp_us(0) {
    if (data && _size) std::memcpy(_data, data, _size);
    _src_mac = Ethernet::Address::BROADCAST();  // Default broadcast address
}

void *       Message::data()       { return _data; }
const void * Message::data() const { return _data; }
unsigned int Message::size() const  { return _size; }