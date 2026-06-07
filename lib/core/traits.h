#pragma once

template<typename T> struct Traits;

class NIC_Base {};

template<>
struct Traits<NIC_Base> {
    static const unsigned int SEND_BUFFERS    = 128;
    static const unsigned int RECEIVE_BUFFERS = 128;
};

template<typename T>
struct Traits {
    static const unsigned int SEND_BUFFERS    = Traits<NIC_Base>::SEND_BUFFERS;
    static const unsigned int RECEIVE_BUFFERS = Traits<NIC_Base>::RECEIVE_BUFFERS;
};