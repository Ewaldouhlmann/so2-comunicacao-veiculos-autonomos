#pragma once

#include <cstdint>

// Reserved port for PTP messages (never used by regular components)
static const uint16_t PTP_PORT = 0xFFFF;

// PTP message types
enum PTPType {
    SYNC_REQ   = 0,
    SYNC       = 1,
    FOLLOW_UP  = 2,
    DELAY_REQ  = 3,
    DELAY_RESP = 4
};

// PTP frame structure for time synchronization messages
// Payload layout: [ type(1) | t1(8) | t3(8) ]
//   type: PTPType enum value
//   t1: Master transmit timestamp or slave receive timestamp (microseconds)
//   t3: Master receive timestamp or slave transmit timestamp (microseconds)
struct PTPFrame {
    uint8_t  type;
    uint64_t t1;
    uint64_t t3;
} __attribute__((packed));