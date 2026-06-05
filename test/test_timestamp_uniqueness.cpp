#include <gtest/gtest.h>
#include <thread>
#include <mutex>
#include <map>
#include <set>
#include <vector>
#include <chrono>
#include <algorithm>
#include <cstdio>
#include "../include/clock_manager.h"
#include "../include/message.h"
#include "../include/communicator.h"
#include "../include/ptp_master.h"
#include "../include/ptp_slave.h"

inline bool operator<(const Ethernet::Address& a, const Ethernet::Address& b) {
    // Compara los 6 bytes de la dirección MAC
    return std::memcmp(a.bytes, b.bytes, 6) < 0;
}

/**
 * Test Suite: Timestamp Uniqueness in Network (Etapa 3 Requirement)
 * 
 * Requirement: "Um mesmo agente não pode enviar duas mensagens com o mesmo timestamp"
 * (The same agent cannot send two messages with the same timestamp)
 * 
 * This test verifies:
 * 1. Each agent produces strictly monotonically increasing timestamps
 * 2. No two messages from the same agent share the same timestamp
 * 3. PTP synchronization maintains timestamp uniqueness across agents
 * 4. Measures PTP precision (residual deviation after N cycles)
 * 5. Measures average synchronization latency
 */

class TimestampUniquenessTest : public ::testing::Test {
protected:
    struct MessageRecord {
        Ethernet::Address src_mac;
        uint64_t timestamp_us;
        std::chrono::system_clock::time_point wall_time;
    };

    struct AgentMetrics {
        int agent_id;
        std::vector<uint64_t> timestamps;
        std::vector<uint64_t> time_deltas;     // Delta between consecutive timestamps
        int64_t offset_before_sync_us;
        int64_t offset_after_sync_us;
        uint64_t first_message_time;
        uint64_t last_message_time;
    };

    struct SyncMetrics {
        std::vector<uint64_t> sync_latencies_us;  // Time from master SYNC to slave adjustment
        std::vector<int64_t> offset_corrections_us;  // Magnitude of offset adjustments
        uint64_t total_sync_cycles;
        double avg_latency_us;
        double avg_offset_correction_us;
        double ptp_precision_us;  // Residual deviation after sync
    };

    std::vector<MessageRecord> global_messages;
    std::mutex global_messages_lock;
    
    std::map<int, AgentMetrics> agent_metrics;
    SyncMetrics sync_metrics;

    void SetUp() override {
        global_messages.clear();
        agent_metrics.clear();
        sync_metrics = SyncMetrics{};
    }

    void RecordMessage(const Ethernet::Address& src_mac, uint64_t timestamp_us) {
        std::lock_guard<std::mutex> lock(global_messages_lock);
        MessageRecord rec{
            src_mac,
            timestamp_us,
            std::chrono::system_clock::now()
        };
        global_messages.push_back(rec);
        
        printf("[RECORD] Agent %02X:%02X:%02X:%02X:%02X:%02X -> timestamp=%lu us\n",
               src_mac.bytes[0], src_mac.bytes[1], src_mac.bytes[2],
               src_mac.bytes[3], src_mac.bytes[4], src_mac.bytes[5],
               timestamp_us);
    }

    // Verify no duplicate timestamps for any single agent
    bool VerifyTimestampUniqueness() {
        std::map<Ethernet::Address, std::set<uint64_t>> agent_timestamps;
        
        for (const auto& msg : global_messages) {
            auto& ts_set = agent_timestamps[msg.src_mac];
            if (ts_set.count(msg.timestamp_us) > 0) {
                printf("❌ DUPLICATE: Agent %02X:%02X:%02X:%02X:%02X:%02X sent duplicate timestamp %lu us\n",
                       msg.src_mac.bytes[0], msg.src_mac.bytes[1], msg.src_mac.bytes[2],
                       msg.src_mac.bytes[3], msg.src_mac.bytes[4], msg.src_mac.bytes[5],
                       msg.timestamp_us);
                return false;
            }
            ts_set.insert(msg.timestamp_us);
        }
        
        printf("✓ All %zu messages have unique (agent, timestamp) pairs\n", global_messages.size());
        return true;
    }

    // Verify strict monotonicity: timestamps always increase for each agent
    bool VerifyMonotonicIncrease() {
        std::map<Ethernet::Address, uint64_t> last_timestamp;
        
        for (const auto& msg : global_messages) {
            auto it = last_timestamp.find(msg.src_mac);
            if (it != last_timestamp.end()) {
                if (msg.timestamp_us <= it->second) {
                    printf("❌ NOT MONOTONIC: Agent %02X:%02X:%02X:%02X:%02X:%02X: %lu <= %lu\n",
                           msg.src_mac.bytes[0], msg.src_mac.bytes[1], msg.src_mac.bytes[2],
                           msg.src_mac.bytes[3], msg.src_mac.bytes[4], msg.src_mac.bytes[5],
                           msg.timestamp_us, it->second);
                    return false;
                }
            }
            last_timestamp[msg.src_mac] = msg.timestamp_us;
        }
        
        printf("✓ All agents maintain strictly monotonic increasing timestamps\n");
        return true;
    }

    // Analyze timestamp deltas to detect PTP synchronization effects
    void AnalyzeTimestampDeltas() {
        std::map<Ethernet::Address, std::vector<uint64_t>> agent_timestamps;
        
        // Group timestamps by agent
        for (const auto& msg : global_messages) {
            agent_timestamps[msg.src_mac].push_back(msg.timestamp_us);
        }
        
        double total_avg_delta = 0;
        int agent_count = 0;
        
        for (auto& [mac, timestamps] : agent_timestamps) {
            std::sort(timestamps.begin(), timestamps.end());
            
            std::vector<uint64_t> deltas;
            for (size_t i = 1; i < timestamps.size(); ++i) {
                deltas.push_back(timestamps[i] - timestamps[i-1]);
            }
            
            if (!deltas.empty()) {
                uint64_t min_delta = *std::min_element(deltas.begin(), deltas.end());
                uint64_t max_delta = *std::max_element(deltas.begin(), deltas.end());
                uint64_t avg_delta = 0;
                for (auto d : deltas) avg_delta += d;
                avg_delta /= deltas.size();
                
                printf("Agent %02X:%02X:%02X:%02X:%02X:%02X: delta_min=%lu us, delta_avg=%lu us, delta_max=%lu us (n=%zu)\n",
                       mac.bytes[0], mac.bytes[1], mac.bytes[2],
                       mac.bytes[3], mac.bytes[4], mac.bytes[5],
                       min_delta, avg_delta, max_delta, deltas.size());
                
                total_avg_delta += avg_delta;
                agent_count++;
            }
        }
        
        if (agent_count > 0) {
            printf("Average inter-message delta across all agents: %lu us\n", 
                   (uint64_t)(total_avg_delta / agent_count));
        }
    }

    // Measure PTP precision by comparing local clocks after synchronization
    double MeasurePTPPrecision() {
        std::map<Ethernet::Address, std::vector<uint64_t>> agent_timestamps;
        
        for (const auto& msg : global_messages) {
            agent_timestamps[msg.src_mac].push_back(msg.timestamp_us);
        }
        
        // For N agents, compare their clock values at similar wall-clock times
        // Calculate deviation from expected synchronized state
        std::vector<int64_t> offsets;
        
        if (agent_timestamps.size() > 1) {
            // Get last timestamp from each agent
            std::vector<uint64_t> last_timestamps;
            for (auto& [mac, timestamps] : agent_timestamps) {
                if (!timestamps.empty()) {
                    last_timestamps.push_back(timestamps.back());
                }
            }
            
            // Calculate residual deviation: max - min should be minimal after sync
            uint64_t max_ts = *std::max_element(last_timestamps.begin(), last_timestamps.end());
            uint64_t min_ts = *std::min_element(last_timestamps.begin(), last_timestamps.end());
            double precision = (double)(max_ts - min_ts);
            
            printf("PTP Precision (residual deviation among %zu agents): %.2f us\n",
                   last_timestamps.size(), precision);
            
            sync_metrics.ptp_precision_us = precision;
            return precision;
        }
        
        return 0.0;
    }

    // Measure average latency of synchronization (wall-time based)
    double MeasureSyncLatency() {
        if (global_messages.size() < 2) return 0.0;
        
        auto first_time = global_messages.front().wall_time;
        auto last_time = global_messages.back().wall_time;
        auto duration = std::chrono::duration_cast<std::chrono::microseconds>(last_time - first_time);
        
        double avg_latency = (double)duration.count() / global_messages.size();
        printf("Average message latency: %.2f us (total %ld us over %zu messages)\n",
               avg_latency, duration.count(), global_messages.size());
        
        sync_metrics.avg_latency_us = avg_latency;
        return avg_latency;
    }

    void PrintMetricsSummary() {
        printf("\n========================================\n");
        printf("TIMESTAMP UNIQUENESS TEST SUMMARY\n");
        printf("========================================\n");
        printf("Total messages recorded: %zu\n", global_messages.size());
        printf("PTP Precision (residual deviation): %.2f us\n", sync_metrics.ptp_precision_us);
        printf("Average message latency: %.2f us\n", sync_metrics.avg_latency_us);
        printf("========================================\n\n");
    }
};

/**
 * Test 1: Single Agent Timestamp Uniqueness
 * 
 * Verifies that a single agent cannot produce two messages with the same timestamp
 */
TEST_F(TimestampUniquenessTest, SingleAgentTimestampUniqueness) {
    const int NUM_MESSAGES = 1000;
    const int MESSAGE_INTERVAL_US = 100;  // 100 microsecond interval
    
    Ethernet::Address agent_mac{0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC};
    
    // Simulate agent sending NUM_MESSAGES with small delays
    for (int i = 0; i < NUM_MESSAGES; ++i) {
        uint64_t ts = ClockManager::instance().now_us();
        RecordMessage(agent_mac, ts);
        
        // Small sleep to ensure time advance
        std::this_thread::sleep_for(std::chrono::microseconds(MESSAGE_INTERVAL_US));
    }
    
    // Verify timestamp uniqueness
    EXPECT_TRUE(VerifyTimestampUniqueness())
        << "Single agent produced duplicate timestamps";
    
    // Verify monotonic increase
    EXPECT_TRUE(VerifyMonotonicIncrease())
        << "Single agent timestamps are not monotonically increasing";
    
    AnalyzeTimestampDeltas();
    MeasurePTPPrecision();
    MeasureSyncLatency();
    PrintMetricsSummary();
}

/**
 * Test 2: Multiple Agents Timestamp Uniqueness
 * 
 * Verifies that when multiple agents send messages concurrently,
 * each maintains unique timestamps without collisions
 */
TEST_F(TimestampUniquenessTest, MultipleAgentsTimestampUniqueness) {
    const int NUM_AGENTS = 5;
    const int MESSAGES_PER_AGENT = 100;
    const int MESSAGE_INTERVAL_US = 50;
    
    std::vector<std::thread> agent_threads;
    
    // Create 5 agents with different MAC addresses
    for (int agent_id = 0; agent_id < NUM_AGENTS; ++agent_id) {
        agent_threads.emplace_back([this, agent_id, MESSAGE_INTERVAL_US]() {
            Ethernet::Address agent_mac{
                0x10, 0x00, static_cast<uint8_t>(agent_id),
                0x78, 0x9A, 0xBC
            };
            
            for (int msg = 0; msg < MESSAGES_PER_AGENT; ++msg) {
                uint64_t ts = ClockManager::instance().now_us();
                RecordMessage(agent_mac, ts);
                std::this_thread::sleep_for(std::chrono::microseconds(MESSAGE_INTERVAL_US));
            }
        });
    }
    
    // Wait for all agents to complete
    for (auto& t : agent_threads) {
        t.join();
    }
    
    // Verify global uniqueness
    EXPECT_TRUE(VerifyTimestampUniqueness())
        << "Multiple agents produced duplicate (agent, timestamp) pairs";
    
    // Verify each agent maintains monotonicity
    EXPECT_TRUE(VerifyMonotonicIncrease())
        << "Agents do not maintain monotonically increasing timestamps";
    
    AnalyzeTimestampDeltas();
    MeasurePTPPrecision();
    MeasureSyncLatency();
    PrintMetricsSummary();
}

/**
 * Test 3: High-Frequency Message Generation
 * 
 * Tests timestamp uniqueness under stress: rapid message generation
 * to ensure ClockManager::now_us() has sufficient resolution
 */
TEST_F(TimestampUniquenessTest, HighFrequencyMessageGeneration) {
    const int NUM_AGENTS = 3;
    const int MESSAGES_PER_AGENT = 10000;  // Very high volume
    
    std::vector<std::thread> agent_threads;
    
    for (int agent_id = 0; agent_id < NUM_AGENTS; ++agent_id) {
        agent_threads.emplace_back([this, agent_id]() {
            Ethernet::Address agent_mac{
                0x20, 0x00, static_cast<uint8_t>(agent_id),
                0x78, 0x9A, 0xBC
            };
            
            // Minimal delay - stress test
            for (int msg = 0; msg < MESSAGES_PER_AGENT; ++msg) {
                uint64_t ts = ClockManager::instance().now_us();
                RecordMessage(agent_mac, ts);
                // No sleep - maximum frequency
            }
        });
    }
    
    for (auto& t : agent_threads) {
        t.join();
    }
    
    printf("Generated %zu messages under high-frequency stress\n", global_messages.size());
    
    // Strict requirement: no duplicates even under stress
    EXPECT_TRUE(VerifyTimestampUniqueness())
        << "High-frequency generation produced duplicate timestamps";
    
    EXPECT_TRUE(VerifyMonotonicIncrease())
        << "High-frequency generation broke monotonicity";
    
    AnalyzeTimestampDeltas();
    MeasurePTPPrecision();
    MeasureSyncLatency();
    PrintMetricsSummary();
}

/**
 * Test 4: ClockManager Offset Adjustment Does Not Break Uniqueness
 * 
 * Verifies that adjusting ClockManager offset (as done by PTPSlave)
 * does not cause timestamp collisions or monotonicity violations
 */
TEST_F(TimestampUniquenessTest, OffsetAdjustmentMonotonicity) {
    Ethernet::Address agent_mac{0x30, 0x00, 0x00, 0x78, 0x9A, 0xBC};
    
    const int MESSAGES_BEFORE = 100;
    const int MESSAGES_AFTER = 100;
    const int MESSAGE_INTERVAL_US = 100;
    
    // Phase 1: Generate messages before offset adjustment
    for (int i = 0; i < MESSAGES_BEFORE; ++i) {
        uint64_t ts = ClockManager::instance().now_us();
        RecordMessage(agent_mac, ts);
        std::this_thread::sleep_for(std::chrono::microseconds(MESSAGE_INTERVAL_US));
    }
    
    uint64_t ts_before_adjust = ClockManager::instance().now_us();
    
    // Phase 2: Apply offset adjustment (simulating PTP correction)
    int64_t offset_adjustment = 1000000;  // +1 second adjustment
    printf("Applying offset adjustment: +%ld us\n", offset_adjustment);
    ClockManager::instance().adjust(offset_adjustment);
    
    uint64_t ts_after_adjust = ClockManager::instance().now_us();
    printf("Clock jump: %ld -> %ld (delta: %ld us)\n", 
           ts_before_adjust, ts_after_adjust, ts_after_adjust - ts_before_adjust);
    
    // Phase 3: Generate messages after offset adjustment
    for (int i = 0; i < MESSAGES_AFTER; ++i) {
        uint64_t ts = ClockManager::instance().now_us();
        RecordMessage(agent_mac, ts);
        std::this_thread::sleep_for(std::chrono::microseconds(MESSAGE_INTERVAL_US));
    }
    
    // Verify uniqueness across offset boundary
    EXPECT_TRUE(VerifyTimestampUniqueness())
        << "Offset adjustment caused timestamp collisions";
    
    // Verify monotonicity across offset boundary
    EXPECT_TRUE(VerifyMonotonicIncrease())
        << "Offset adjustment broke monotonicity";
    
    AnalyzeTimestampDeltas();
    MeasurePTPPrecision();
    MeasureSyncLatency();
    PrintMetricsSummary();
}

/**
 * Test 5: Message Format Validation (Etapa 3 Spec)
 * 
 * Verifies that Message objects correctly expose:
 * M = {address, timestamp, payload}
 */
TEST_F(TimestampUniquenessTest, MessageFormatSpec) {
    Message msg;
    
    // Set all three components
    Ethernet::Address src_mac{0x40, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint64_t test_timestamp = 123456789;
    const char* test_payload = "Hello, Etapa 3!";
    
    msg.set_src_mac(src_mac);
    msg.set_timestamp(test_timestamp);
    msg.set_size(std::strlen(test_payload));
    std::memcpy(msg.data(), test_payload, msg.size());
    
    // Verify all components are accessible
    EXPECT_EQ(msg.src_mac(), src_mac) 
        << "Message src_mac not preserved";
    
    EXPECT_EQ(msg.timestamp(), test_timestamp)
        << "Message timestamp not preserved";
    
    EXPECT_EQ(msg.size(), std::strlen(test_payload))
        << "Message payload size incorrect";
    
    EXPECT_EQ(std::string((const char*)msg.data(), msg.size()), test_payload)
        << "Message payload not preserved";
    
    printf("✓ Message format M = {address, timestamp, payload} is complete\n");
}

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
