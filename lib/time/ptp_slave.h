#pragma once

#include "clock_manager.h"
#include "../../app/spatial.h"
#include "ptp_defs.h"
#include "../core/buffer.h"
#include "../network/ethernet.h"
#include <thread>
#include <atomic>
#include <mutex>
#include <queue>
#include <condition_variable>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cassert>

/**
 * PTP (Precision Time Protocol) Slave node implementation (Time Receiver).
 * 
 * Runs in a dedicated thread and synchronizes its local clock to the master's time.
 * Implements the slave side of a simplified 1-to-N PTP handshake:
 * 
 * 1. Wait for SYNC(t1) from master
 * 2. Record slave receive time: t2 = ClockManager::now_us()
 * 3. Receive FOLLOW_UP(t1) with precise master timestamp
 * 4. Send DELAY_REQ(t3) with slave transmit time: t3 = ClockManager::now_us()
 * 5. Wait for DELAY_RESP(t4, t3) from master
 * 6. Extract master receive time: t4
 * 7. Calculate offset: ((t2 - t1) + (t4 - t3)) / 2
 * 8. Apply offset: ClockManager::adjust(offset)
 * 9. Repeat next cycle
 * 
 * Offset calculation derivation:
 *   Master → Slave delay: t2 - t1 (includes network + processing delay one-way)
 *   Slave → Master delay: t4 - t3 (includes network + processing delay return)
 *   Assumed symmetric network: average = ((t2-t1) + (t4-t3)) / 2
 *   Slave clock ahead offset = (t2-t1) - average = ((t2-t1) - (t4-t3)) / 2
 *   Or equivalently: ((t2 - t1) + (t4 - t3)) / 2 for net adjustment
 */
template<typename Protocol_T>
class PTPSlave {
public:
    typedef Buffer<Ethernet::Frame>               Buffer_t;
    typedef Ethernet::Address                     Address;

    /**
     * Constructor.
     * 
     * @param proto Protocol on PTP_PORT for sending/receiving synchronization messages
     * @param sync_timeout_ms Timeout waiting for SYNC message (default: 500ms)
     */
    PTPSlave(
        Protocol_T * proto,
        unsigned int sync_period_ms = 5000,
        unsigned int sync_timeout_ms = 10000
    ):
        _proto(proto),
        _sync_period_ms(sync_period_ms),
        _sync_timeout_ms(sync_timeout_ms)
    {
        assert(_proto);
    }

    ~PTPSlave() {
        stop();
    };

    /**
     * Start the PTP slave thread.
     * 
     * @return 0 on success, -1 if already running
     */
    int start() {
        if (_running.load()) return -1;

        _stop_requested.store(false);
        _running.store(true);
        _thread = new std::thread(&PTPSlave::_sync_loop, this);

        printf("[PTPSlave] Thread started\n");
        return 0;
    }

    /**
     * Stop the PTP slave thread (blocks until thread exits).
     */
    void stop() {
        if (!_running.load()) return;

        printf("[PTPSlave] Stopping...\n");
        _stop_requested.store(true);
        _cv.notify_all();

        if (_thread) {
            _thread->join();
            delete _thread;
            _thread = nullptr;
        }

        _running.store(false);
        printf("[PTPSlave] Stopped\n");
    }

    /**
     * Check if slave is running.
     */
    bool is_running() const {
        return _running.load();
    }

    /**
     * Get the last calculated offset (in microseconds).
     */
    int64_t get_last_offset() const{
        return _last_offset_us.load();
    }
    
    /**
     * Get the last synchronization error (for diagnostics).
     * This is the calculated offset that was applied to ClockManager.
     */
    int64_t get_last_sync_error() const{
        return _last_sync_error_us.load();
    }


    void handle_frame(Buffer_t * buf) {
        if (!buf) return;

        PTPEvent evt {};
        uint64_t rx_ts = ClockManager::instance().now_us();
        evt.rx_timestamp = rx_ts;

        int n = _proto->unmarshal(
            buf,
            &evt.src_mac,
            nullptr,
            &evt.frame,
            sizeof(PTPFrame)
        );

        if (n < (int)sizeof(PTPFrame)) return;

        {
            std::lock_guard<std::mutex> lock(_queue_lock);
            _events.push(evt);
        }
        _cv.notify_one();

        _proto->free(buf);
    }



private:
    struct PTPEvent {
        Address src_mac;
        PTPFrame frame;
        uint64_t rx_timestamp;
    };

    Protocol_T * _proto;

    // Configuration (timeouts in milliseconds)
    static constexpr int64_t SYNC_THRESHOLD_US = 5000;
    unsigned int _sync_period_ms;
    unsigned int _sync_timeout_ms;
    unsigned int _follow_up_timeout_ms;
    unsigned int _delay_resp_timeout_ms;
    uint32_t _sync_cycle = 0;

    // Thread management
    std::thread* _thread = nullptr;
    std::atomic<bool> _running{false};
    std::atomic<bool> _stop_requested{false};

    std::queue<PTPEvent> _events;

    std::mutex _queue_lock;
    std::condition_variable _cv;

    Address _master_mac {};

    bool _got_sync = false;
    bool _got_follow_up = false;

    uint64_t _t1 = 0;
    uint64_t _t2 = 0;
    uint64_t _t3 = 0;
    uint64_t _t4 = 0;

    
    // Statistics/diagnostics
    std::atomic<int64_t> _last_offset_us { 0 };
    std::atomic<int64_t> _last_sync_error_us{0};

private: 
    // Main synchronization loop
    void _sync_loop() {
        printf("[PTPSlave] Synchronization loop started\n");
        
        while (!_stop_requested.load()) {

            auto last_sync_time = std::chrono::steady_clock::now();

            _request_sync();

            auto deadline = last_sync_time + std::chrono::milliseconds(_sync_period_ms);
            
            while (std::chrono::steady_clock::now() < deadline && !_stop_requested.load()) {
                PTPEvent evt {};
                bool got_event = false;
                {
                    std::unique_lock<std::mutex> lock(_queue_lock);
                    _cv.wait_for(
                        lock,
                        std::chrono::milliseconds(100),
                        [this] {
                            return !_events.empty()
                                || _stop_requested.load();
                        }
                    );

                    if (!_events.empty()) {
                        evt = _events.front();
                        _events.pop();
                        got_event = true;
                    }
                }
                
                if (_stop_requested.load()) {
                    break;
                }

                if (!got_event) {
                    auto now = std::chrono::steady_clock::now();
                    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sync_time);
                    if (elapsed.count() > _sync_timeout_ms) {
                        // printf("[PTPSlave] Sync timeout\n");
                        _reset_cycle();
                        _request_sync();                      
                        last_sync_time = now;
                    }
                    continue;
                }

                last_sync_time = std::chrono::steady_clock::now();
                _process_event(evt);
            }
        }
    }

    void _request_sync() {

        PTPFrame req {};
        req.type = SYNC_REQ;

        _proto->send(
            Address::BROADCAST(),
            PTP_PORT,
            PTP_PORT,
            &req,
            sizeof(req)
        );

        // printf("[PTPSlave] SYNC_REQUEST sent\n");
    }

    void _process_event(const PTPEvent & evt) {
        switch(evt.frame.type) {
            case SYNC:
                _handle_sync(evt);
                break;
            case FOLLOW_UP:
                _handle_follow_up(evt);
                break;
            case DELAY_RESP:
                _handle_delay_resp(evt);
                break;
            default:
                break;
        }    
    }

    void _handle_sync(const PTPEvent & evt) {
        _master_mac = evt.src_mac;
        _t1 = evt.frame.t1;
        _t2 = evt.rx_timestamp;
        _got_sync = true;
        // printf("[PTPSlave] SYNC received t1=%llu t2=%llu\n", _t1, _t2);
    }

    void _handle_follow_up(const PTPEvent & evt) {
        if (!_got_sync) {
            return;
        }
        if (evt.src_mac != _master_mac) {
            return;
        }

        // printf("[PTPSlave] FOLLOW_UP received from master vm%d\n", evt.src_mac.bytes[4]);

        _t1 = evt.frame.t1;
        _got_follow_up = true;
        // printf("[PTPSlave] FOLLOW_UP received precise t1=%llu\n", _t1);

        _send_delay_request();
    }

    /**
     * Send a DELAY_REQ message to the master.
     * 
     * @return t3 (slave transmit time)
     */
    uint64_t _send_delay_request() {
        _t3 = ClockManager::instance().now_us();

        PTPFrame frame {};
        frame.type = DELAY_REQ;
        frame.t1   = _t3;
        frame.t3   = 0;

        int result = _proto->send(
            _master_mac,
            PTP_PORT,
            PTP_PORT,
            &frame,
            sizeof(frame),
            _t3
        );

        // printf("[PTPSlave] DELAY_REQ sent t3=%llu result=%d\n",_t3, result);

        return _t3;
    }

    void _handle_delay_resp(const PTPEvent & evt) {
        if (!_got_follow_up) {
            return;
        }
        if (evt.src_mac != _master_mac) {
            return;
        }

        _t4 = evt.frame.t1;
        // uint64_t echoed_t3 = evt.frame.t3;
        // if (echoed_t3 != _t3) {
            // printf("[PTPSlave] DELAY_RESP invalid t3 echo\n");
            // return;
        // }

        _calculate_and_apply_offset();
        _reset_cycle();
    }
    /**
     * Calculate and apply time offset.
     * 
     * @param t1 Master transmit time
     * @param t2 Slave receive time (from SYNC)
     * @param t3 Slave transmit time (from DELAY_REQ)
     * @param t4 Master receive time (from DELAY_RESP)
     * @return Offset applied to ClockManager (in microseconds)
     */
    int64_t _calculate_and_apply_offset() {
        //   Offset calculation:
        //   Master → Slave one-way delay: d_ms = (t2 - t1)
        //   Slave → Master one-way delay: d_sm = (t4 - t3)
        //   
        //   Assuming symmetric network, the clock correction to apply is:
        //   correction = (d_sm - d_ms) / 2
        //   which is equivalent to:
        //   correction = ((t4 - t3) - (t2 - t1)) / 2
        //   
        //   This is the value that must be added to the local clock so it
        //   moves toward the master's time.

        int64_t d_ms = static_cast<int64_t>(_t2) - static_cast<int64_t>(_t1);  // Master → Slave
        int64_t d_sm = static_cast<int64_t>(_t4) - static_cast<int64_t>(_t3);  // Slave → Master

        // Clock correction to apply to the slave clock.
        int64_t offset = (d_sm - d_ms) / 2;

        // printf("[PTPSlave] Timestamps: t1=%llu, t2=%llu, t3=%llu, t4=%llu\n", _t1, _t2, _t3, _t4);
        // printf("[PTPSlave] d_ms=%lld us, d_sm=%lld us, clock_offset=%lld us\n", d_ms, d_sm, offset);

        ClockManager::instance().adjust(offset);

        // Store for diagnostics
        _last_offset_us.store(offset);
        _last_sync_error_us.store(offset);

        _sync_cycle++;

        printf(
            "[PTPSlave] Cycle=%u offset=%lld us\n",
            _sync_cycle,
            offset
        );

        if (std::llabs(offset) <= SYNC_THRESHOLD_US) {
            printf(
                "[PTPSlave] CLOCK SYNCHRONIZED "
                "(offset=%lld us <= %lld us) — re-sincronização periódica continua\n",
                std::llabs(offset),
                SYNC_THRESHOLD_US
            );
        }

        return offset;
    }

    void _reset_cycle() {
        _got_sync = false;
        _got_follow_up = false;

        _t1 = 0;
        _t2 = 0;
        _t3 = 0;
        _t4 = 0;
    }
};