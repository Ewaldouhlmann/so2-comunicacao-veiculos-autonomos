#pragma once

#include "clock_manager.h"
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

template<typename Protocol_T>
class PTPMaster {
public:
    typedef Buffer<Ethernet::Frame> Buffer_t;
    typedef Ethernet::Address       Address;

    PTPMaster(
        Protocol_T * proto
    )
        :
          _proto(proto)
    {
        assert(_proto);
    }

    ~PTPMaster() {
        stop();
    }

    int start() {

        if (_running.load()) {
            return -1;
        }

        _stop_requested.store(false);
        _running.store(true);

        printf("[PTPMaster] Started\n");

        return 0;
    }

    void stop() {

        if (!_running.load()) {
            return;
        }

        _stop_requested.store(true);
        _cv.notify_all();

        _running.store(false);

        printf("[PTPMaster] Stopped\n");
    }

    bool is_running() const {
        return _running.load();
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

        switch(evt.frame.type) {
            case SYNC_REQ:
                _handle_sync_request(evt);
                break;

            case DELAY_REQ:
                _handle_delay_req(evt);
                break;

            default:
                break;
        }

        _proto->free(buf);

    }

private:

    struct PTPEvent {
        Address src_mac;
        PTPFrame frame;
        uint64_t rx_timestamp;
    };

    Protocol_T * _proto;

    std::atomic<bool> _running { false };
    std::atomic<bool> _stop_requested { false };

    std::queue<PTPEvent> _events;

    std::mutex _queue_lock;
    std::condition_variable _cv;

private:

    void _handle_sync_request(const PTPEvent & evt) {
        uint64_t t1 = ClockManager::instance().now_us();
        printf("[PTPMaster] Handling SYNC request from slave vm%d\n", evt.src_mac.bytes[4]);
        _send_sync(evt.src_mac, t1);
        _send_follow_up(evt.src_mac, t1);
    }

    void _send_sync(Address slave_mac, uint64_t t1) {
        PTPFrame frame {};
        frame.type = SYNC;
        frame.t1   = t1;
        frame.t3   = 0;

        int result = _proto->send(
            slave_mac,
            PTP_PORT,
            PTP_PORT,
            &frame,
            sizeof(frame),
            t1
        );

        printf(
            "[PTPMaster] SYNC t1=%llu result=%d\n",
            t1,
            result
        );
    }

    void _send_follow_up(Address slave_mac, uint64_t t1) {
        PTPFrame frame {};
        frame.type = FOLLOW_UP;
        frame.t1   = t1;
        frame.t3   = 0;


        int result = _proto->send(
            slave_mac,
            PTP_PORT,
            PTP_PORT,
            &frame,
            sizeof(frame),
            t1
        );

        printf(
            "[PTPMaster] FOLLOW_UP t1=%llu result=%d\n",
            t1,
            result
        );
    }

    void _handle_delay_req(const PTPEvent & evt) {
        uint64_t t4 = ClockManager::instance().now_us();

        PTPFrame frame {};
        frame.type = DELAY_RESP;
        frame.t1   = t4;
        frame.t3   = evt.frame.t1;

        int result = _proto->send(
            evt.src_mac,
            PTP_PORT,
            PTP_PORT,
            &frame,
            sizeof(frame),
            t4
        );

        printf(
            "[PTPMaster] DELAY_RESP t4=%llu result=%d\n",
            t4,
            result
        );
    }
};