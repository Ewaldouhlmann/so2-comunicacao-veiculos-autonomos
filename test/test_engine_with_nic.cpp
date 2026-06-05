#include "nic.h"
#include "engine.h"
#include <cstdio>
#include <cstring>

// Engine em loopback para teste sem depender de socket real
class TestLoopbackEngine : public Engine
{
    Ethernet::Frame _buffer;
    bool _has_frame = false;
    
public:
    TestLoopbackEngine() : Engine("loopback_test") {}
    
    int send(const Ethernet::Frame & frame) override
    {
        printf("  [SEND] Frame enviado (tipo: 0x%04X, tamanho: %u)\n", 
               frame.protocol(), frame.size());
        _buffer = frame;
        _has_frame = true;
        return 14 + frame.size();
    }
    
    int receive(Ethernet::Frame & frame) override
    {
        if (!_has_frame) {
            printf("  [RECV] Nenhum frame disponível\n");
            return 0;
        }
        printf("  [RECV] Frame recebido (tipo: 0x%04X, tamanho: %u)\n", 
               _buffer.protocol(), _buffer.size());
        frame = _buffer;
        _has_frame = false;
        return 14 + frame.size();
    }
    
    bool has_frame(unsigned int timeout_ms = 0) const override
    {
        return _has_frame;
    }
};

void test_nic_with_loopback_engine()
{
    printf("=== TESTE 1: NIC + LoopbackEngine ===\n");
    
    NIC<TestLoopbackEngine> nic;
    
    Ethernet::Address dst = {};
    memset(dst.addr, 0xFF, 6);
    
    const char* msg = "Hello from NIC!";
    int sent = nic.send(dst, 0x0800, msg, strlen(msg));
    
    if (sent > 0) {
        printf("✓ Mensagem enviada via NIC (%d bytes)\n", sent);
    } else {
        printf("✗ Falha ao enviar mensagem\n");
    }
    
    printf("\n");
}

void test_nic_statistics()
{
    printf("=== TESTE 2: Estatísticas da NIC ===\n");
    
    NIC<TestLoopbackEngine> nic;
    Ethernet::Address dst = {};
    memset(dst.addr, 0xFF, 6);
    
    nic.send(dst, 0x0800, "msg1", 4);
    nic.send(dst, 0x0800, "msg2", 4);
    nic.send(dst, 0x0800, "msg3", 4);
    
    const auto& stats = nic.statistics();
    printf("Estatísticas:\n");
    printf("  TX Packets: %u (esperado: 3)\n", stats.tx_packets);
    printf("  TX Bytes:   %u (esperado: 12)\n", stats.tx_bytes);
    printf("  RX Packets: %u (esperado: 0)\n", stats.rx_packets);
    printf("  RX Bytes:   %u (esperado: 0)\n", stats.rx_bytes);
    
    if (stats.tx_packets == 3 && stats.tx_bytes == 12) {
        printf("✓ Estatísticas corretas\n");
    } else {
        printf("✗ Estatísticas incorretas\n");
    }
    printf("\n");
}

void test_nic_oversized_frame()
{
    printf("=== TESTE 3: Frame Muito Grande ===\n");
    
    NIC<TestLoopbackEngine> nic;
    Ethernet::Address dst = {};
    memset(dst.addr, 0xFF, 6);
    
    unsigned char large_data[Ethernet::MTU + 100];
    memset(large_data, 'A', sizeof(large_data));
    
    int result = nic.send(dst, 0x0800, large_data, sizeof(large_data));
    
    if (result < 0) {
        printf("✓ Frame rejeitado corretamente\n");
    } else {
        printf("✗ Frame deveria ter sido rejeitado\n");
    }
    printf("\n");
}

void test_nic_address()
{
    printf("=== TESTE 4: Endereço MAC da NIC ===\n");
    
    NIC<TestLoopbackEngine> nic;
    
    Ethernet::Address addr;
    memset(addr.addr, 0x00, 6);
    addr.addr[5] = 0x42;
    
    nic.address(addr);
    
    const auto& retrieved_addr = nic.address();
    printf("Endereço MAC definido: %02X:%02X:%02X:%02X:%02X:%02X\n",
           retrieved_addr.addr[0], retrieved_addr.addr[1], retrieved_addr.addr[2],
           retrieved_addr.addr[3], retrieved_addr.addr[4], retrieved_addr.addr[5]);
    
    if (retrieved_addr.addr[5] == 0x42) {
        printf("✓ Endereço MAC configurado corretamente\n");
    } else {
        printf("✗ Endereço MAC incorreto\n");
    }
    printf("\n");
}

int main()
{
    printf("╔═════════════════════════════════════════╗\n");
    printf("║  TESTES: NIC + ENGINE (LOOPBACK)      ║\n");
    printf("╚═════════════════════════════════════════╝\n\n");
    
    test_nic_with_loopback_engine();
    test_nic_statistics();
    test_nic_oversized_frame();
    test_nic_address();
    
    printf("╔═════════════════════════════════════════╗\n");
    printf("║  TESTES CONCLUÍDOS                      ║\n");
    printf("╚═════════════════════════════════════════╝\n");
    
    return 0;
}