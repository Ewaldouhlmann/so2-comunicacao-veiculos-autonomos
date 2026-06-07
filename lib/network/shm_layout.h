#pragma once
#include "ethernet.h"
#include "../core/buffer.h"
#include <cstdint>
#include <atomic>
#include <pthread.h>

#define SHM_SLOTS 256

struct ShmMessage {
    uint16_t buffer_idx;
    uint16_t size;
};

struct ShmLayout {
    pthread_mutex_t mutex;
    pthread_cond_t  cond;
    std::atomic<uint32_t> write_idx;
    Buffer<Ethernet::Frame> buffer_pool[SHM_SLOTS];
    ShmMessage messages[SHM_SLOTS];   
};