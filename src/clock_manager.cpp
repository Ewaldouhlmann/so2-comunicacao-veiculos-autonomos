#include "../lib/time/clock_manager.h"

#include <sys/mman.h>
#include <time.h>
#include <cstdio>
#include <cstdlib>
#include <new>

ClockManagerSharedState * ClockManager::_shared_state = nullptr;
std::once_flag ClockManager::_init_flag;

ClockManager::ClockManager() {
    _shared_state = _init_shared_state();
}

ClockManager& ClockManager::instance() {
    static ClockManager _instance;
    return _instance;
}

ClockManagerSharedState * ClockManager::_init_shared_state() {
    std::call_once(_init_flag, []() {
        void * mapped = mmap(nullptr, sizeof(ClockManagerSharedState),
                             PROT_READ | PROT_WRITE,
                             MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (mapped == MAP_FAILED) {
            std::perror("mmap ClockManagerSharedState");
            std::abort();
        }

        _shared_state = new (mapped) ClockManagerSharedState();
    });

    return _shared_state;
}

uint64_t ClockManager::_realtime_now_us() {
    struct timespec ts {};
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        std::perror("clock_gettime(CLOCK_REALTIME)");
        std::abort();
    }

    return static_cast<uint64_t>(ts.tv_sec) * 1000000ULL +
           static_cast<uint64_t>(ts.tv_nsec / 1000ULL);
}

uint64_t ClockManager::now_us() const {
    ClockManagerSharedState * state = _shared_state ? _shared_state : _init_shared_state();

    int64_t base_time = static_cast<int64_t>(_realtime_now_us());
    int64_t offset = state->offset_us.load(std::memory_order_acquire);
    int64_t adjusted = base_time + offset;
    if (adjusted < 0) {
        adjusted = 0;
    }

    uint64_t candidate = static_cast<uint64_t>(adjusted);
    uint64_t last = state->last_us.load(std::memory_order_acquire);

    while (true) {
        if (candidate <= last) {
            candidate = last + 1;
        }

        if (state->last_us.compare_exchange_weak(
                last, candidate,
                std::memory_order_release,
                std::memory_order_acquire)) {
            return candidate;
        }
    }
}

void ClockManager::adjust(int64_t delta_us) {
    ClockManagerSharedState * state = _shared_state ? _shared_state : _init_shared_state();

    int64_t current = state->offset_us.load(std::memory_order_acquire);

    int64_t smoothed_delta = static_cast<int64_t>(delta_us * 0.2);

    int64_t updated = current + smoothed_delta;

    state->offset_us.store(updated, std::memory_order_release);
}

int64_t ClockManager::get_offset() const {
    ClockManagerSharedState * state = _shared_state ? _shared_state : _init_shared_state();
    return state->offset_us.load(std::memory_order_acquire);
}

void ClockManager::reset_offset() {
    ClockManagerSharedState * state = _shared_state ? _shared_state : _init_shared_state();
    state->offset_us.store(0, std::memory_order_release);
}
