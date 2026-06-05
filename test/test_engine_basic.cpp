#include "engine.h"
#include <cstdio>
#include <cstring>

void test_engine_creation()
{
    printf("=== TESTE 1: Criação do Engine ===\n");
    
    // Usa RawEngine em vez de Engine (que é abstrata)
    RawEngine engine("lo");
    
    if (engine.valid()) {
        printf("✓ Engine criado com sucesso\n");
        printf("  Interface: %s\n", engine.iface().c_str());
    } else {
        printf("✗ Falha ao criar Engine\n");
    }
    printf("\n");
}

void test_engine_send()
{
    printf("=== TESTE 2: Envio de Frame ===\n");
    
    RawEngine engine("lo");
    
    if (!engine.valid()) {
        printf("✗ Engine não válido\n");
        return;
    }
    
    Ethernet::Frame frame;
    
    // Define endereço broadcast (chama setter dst())
    Ethernet::Address broadcast;
    memset(broadcast.addr, 0xFF, 6);
    frame.dst(broadcast);
    
    // Define MAC origem (chama setter src())
    Ethernet::Address origin;
    memset(origin.addr, 0x00, 6);
    origin.addr[5] = 0x01;
    frame.src(origin);
    
    // Define tipo de protocolo IPv4 (chama setter protocol())
    frame.protocol(0x0800);
    
    // Define payload (chama setter size())
    const char* msg = "Hello from Engine!";
    frame.size(strlen(msg));
    memcpy(frame.payload(), msg, frame.size());
    
    printf("Frame a enviar:\n");
    printf("  DST: %02X:%02X:%02X:%02X:%02X:%02X\n",
           frame.dst().addr[0], frame.dst().addr[1], frame.dst().addr[2],
           frame.dst().addr[3], frame.dst().addr[4], frame.dst().addr[5]);
    printf("  SRC: %02X:%02X:%02X:%02X:%02X:%02X\n",
           frame.src().addr[0], frame.src().addr[1], frame.src().addr[2],
           frame.src().addr[3], frame.src().addr[4], frame.src().addr[5]);
    printf("  Type: 0x%04X\n", frame.protocol());
    printf("  Payload: %s (tamanho: %u)\n", (char*)frame.payload(), frame.size());
    
    int sent = engine.send(frame);
    if (sent > 0) {
        printf("✓ Frame enviado com sucesso (%d bytes)\n", sent);
    } else {
        printf("✗ Falha ao enviar frame\n");
    }
    printf("\n");
}

void test_engine_receive()
{
    printf("=== TESTE 3: Recebimento de Frame (loopback) ===\n");
    
    RawEngine engine("lo");
    
    if (!engine.valid()) {
        printf("✗ Engine não válido\n");
        return;
    }
    
    Ethernet::Frame send_frame;
    
    Ethernet::Address broadcast;
    memset(broadcast.addr, 0xFF, 6);
    send_frame.dst(broadcast);
    
    Ethernet::Address origin;
    memset(origin.addr, 0x00, 6);
    origin.addr[5] = 0x01;
    send_frame.src(origin);
    
    send_frame.protocol(0x0800);
    
    const char* msg = "Test message";
    send_frame.size(strlen(msg));
    memcpy(send_frame.payload(), msg, send_frame.size());
    
    printf("Enviando frame...\n");
    int sent = engine.send(send_frame);
    if (sent <= 0) {
        printf("✗ Falha ao enviar frame\n");
        return;
    }
    
    printf("Esperando recebimento...\n");
    Ethernet::Frame recv_frame;
    
    if (engine.has_frame(1000)) {
        printf("✓ Frame disponível\n");
        
        int received = engine.receive(recv_frame);
        if (received > 0) {
            printf("✓ Frame recebido com sucesso (%d bytes)\n", received);
            printf("  Payload: %s\n", (char*)recv_frame.payload());
        } else {
            printf("✗ Erro ao receber frame\n");
        }
    } else {
        printf("⚠ Nenhum frame disponível (timeout)\n");
    }
    printf("\n");
}

void test_engine_frame_size()
{
    printf("=== TESTE 4: Validação de Tamanho ===\n");
    
    RawEngine engine("lo");
    
    if (!engine.valid()) {
        printf("✗ Engine não válido\n");
        return;
    }
    
    Ethernet::Frame frame;
    
    Ethernet::Address broadcast;
    memset(broadcast.addr, 0xFF, 6);
    frame.dst(broadcast);
    
    Ethernet::Address origin;
    memset(origin.addr, 0x00, 6);
    frame.src(origin);
    frame.protocol(0x0800);
    
    // Teste 1: Payload pequeno (OK)
    frame.size(100);
    int result = engine.send(frame);
    printf("Payload 100 bytes: %s\n", result > 0 ? "✓ OK" : "✗ ERRO");
    
    // Teste 2: Payload máximo (OK)
    frame.size(Ethernet::MTU);
    result = engine.send(frame);
    printf("Payload %u bytes (MTU): %s\n", Ethernet::MTU, result > 0 ? "✓ OK" : "✗ ERRO");
    
    // Teste 3: Payload muito grande (ERRO)
    frame.size(Ethernet::MTU + 1);
    result = engine.send(frame);
    printf("Payload %u bytes (MTU+1): %s\n", Ethernet::MTU + 1, 
           result > 0 ? "✗ NÃO DEVERIA PASSAR" : "✓ REJEITADO CORRETAMENTE");
    printf("\n");
}

void test_engine_has_frame_timeout()
{
    printf("=== TESTE 5: has_frame com Timeout ===\n");
    
    RawEngine engine("lo");
    
    if (!engine.valid()) {
        printf("✗ Engine não válido\n");
        return;
    }
    
    printf("Testando has_frame() com timeout 500ms (sem envio)...\n");
    bool has = engine.has_frame(500);
    printf("Resultado: %s\n", has ? "✓ Frame disponível" : "⚠ Timeout (esperado)");
    printf("\n");
}

int main()
{
    printf("╔════════════════════════════════════════╗\n");
    printf("║  TESTES DO ENGINE (RAW SOCKETS)       ║\n");
    printf("╚════════════════════════════════════════╝\n\n");
    
    test_engine_creation();
    test_engine_send();
    test_engine_frame_size();
    test_engine_has_frame_timeout();
    test_engine_receive();
    
    printf("╔════════════════════════════════════════╗\n");
    printf("║  TESTES CONCLUÍDOS                     ║\n");
    printf("╚════════════════════════════════════════╝\n");
    
    return 0;
}