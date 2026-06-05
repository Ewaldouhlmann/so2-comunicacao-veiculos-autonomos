#include <iostream>
#include <queue>
#include <mutex>
#include <cstring>
#include <cstdio>
#include <cstdint>
#include <vector>

// Simular a estrutura LogMessage do app.cpp
struct LogMessage {
    uint64_t timestamp_us;
    uint8_t src_mac[6];
    uint8_t dst_mac[6];
    uint16_t src_port;
    uint16_t dst_port;
    char payload[256];
    bool is_sent;
};

// Simular o logging
std::queue<LogMessage> g_message_log;
std::mutex g_log_mutex;

void log_message(uint8_t src_mac[6], uint16_t src_port, 
                 uint8_t dst_mac[6], uint16_t dst_port,
                 const char* payload, bool is_sent) {
    LogMessage msg;
    msg.timestamp_us = 1000000 + g_message_log.size() * 1000;  // Simular timestamps
    std::memcpy(msg.src_mac, src_mac, 6);
    std::memcpy(msg.dst_mac, dst_mac, 6);
    msg.src_port = src_port;
    msg.dst_port = dst_port;
    std::strncpy(msg.payload, payload, sizeof(msg.payload) - 1);
    msg.payload[sizeof(msg.payload) - 1] = '\0';
    msg.is_sent = is_sent;
    
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        g_message_log.push(msg);
    }
}

void print_mac(const uint8_t mac[6], uint16_t port) {
    printf("%02X:%02X:%02X:%02X:%02X:%02X:%hu", 
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], port);
}

void print_message_log() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    
    printf("\n=== MENSAJE LOG ===\n");
    int count = 1;
    while (!g_message_log.empty()) {
        const LogMessage& msg = g_message_log.front();
        printf("%d. [%s] ts=%llu µs origem=", 
               count, msg.is_sent ? "SENT" : "RECV", (unsigned long long)msg.timestamp_us);
        
        print_mac(msg.src_mac, msg.src_port);
        printf(" destino=");
        print_mac(msg.dst_mac, msg.dst_port);
        printf(" payload='%s'\n", msg.payload);
        
        g_message_log.pop();
        count++;
    }
    printf("==================\n");
}

int main() {
    // Test data
    uint8_t mac1[6] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
    uint8_t mac2[6] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x02};
    uint8_t mac3[6] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x03};
    
    // Test logging 10 messages
    printf("Simulando 10 mensagens...\n");
    
    for (int i = 0; i < 10; i++) {
        char payload[256];
        snprintf(payload, sizeof(payload), "MSG_%05d", i);
        
        if (i % 2 == 0) {
            // Sent from VM1 sensor to VM2 ECU
            log_message(mac1, 5001, mac2, 5002, payload, true);
        } else {
            // Received on VM2 ECU from VM1 sensor
            log_message(mac1, 5001, mac2, 5002, payload, false);
        }
    }
    
    // También log some messages to VM3
    for (int i = 0; i < 5; i++) {
        char payload[256];
        snprintf(payload, sizeof(payload), "MSG_%05d", 100 + i);
        
        log_message(mac1, 5001, mac3, 5003, payload, true);
    }
    
    // Print the log
    print_message_log();
    
    return 0;
}
