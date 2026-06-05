#pragma once
#include <cstdint>
#include <atomic>
#include <mutex>

struct ClockManagerSharedState {
    std::atomic<int64_t> offset_us{0};
    std::atomic<uint64_t> last_us{0};
};

/**
 * Thread-safe clock manager singleton that provides adjustable timestamping.
 * Uses CLOCK_REALTIME as the base and keeps shared state in process-shared
 * memory so all processes of the same VM observe the same time adjustments.
 */
class ClockManager {
public:
    /**
     * Get singleton instance.
     */
    static ClockManager& instance();

    /**
    * Get current time in microseconds since the UNIX epoch.
    * Includes any applied offset and is strictly monotonic across processes.
     * 
     * @return Time in microseconds as uint64_t
     */
    uint64_t now_us() const;

    /**
     * Adjust the clock offset atomically.
     * The offset is added to all subsequent now_us() calls.
     * 
     * @param offset_us Offset in microseconds to add (can be positive or negative)
     */
    void adjust(int64_t offset_us);

    /**
     * Get current offset value.
     * 
     * @return Current offset in microseconds
     */
    int64_t get_offset() const;

    /**
     * Reset offset to zero.
     */
    void reset_offset();

private:
    ClockManager();
    ~ClockManager() = default;

    // Delete copy operations
    ClockManager(const ClockManager&) = delete;
    ClockManager& operator=(const ClockManager&) = delete;

    static ClockManagerSharedState * _shared_state;
    static std::once_flag _init_flag;

    static uint64_t _realtime_now_us();
    static ClockManagerSharedState * _init_shared_state();
};
