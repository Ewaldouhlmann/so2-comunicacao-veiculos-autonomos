#pragma once
#include "ethernet.h"
#include "../core/buffer.h"
#include <string>
#include <semaphore.h>

class Engine_Socket {
public:
    static const unsigned int POOL_SIZE = 256;

    explicit Engine_Socket(const std::string & iface = "eth0");
    ~Engine_Socket();
    
    int send(const Ethernet::Frame & frame, unsigned int payload_size);
    int receive(Ethernet::Frame & frame);
    
    int fd() const;
    const Ethernet::Address & mac() const { return _mac; }

    // Bloqueia (backpressure) se não há buffer livre — produtor para quando a fila enche.
    Buffer<Ethernet::Frame> * get_free_buffer() {
        sem_wait(&_free_sem);   // decrementa contador de buffers livres; bloqueia se 0
        for (unsigned int i = 0; i < POOL_SIZE; i++) {
            if (_buffer[i].empty()) return &_buffer[i];
        }
        // Não deveria chegar aqui, mas se chegar, devolve semáforo
        sem_post(&_free_sem);
        return nullptr;
    }

    // Chamado por NIC::free() após processar o buffer — libera slot e acorda produtor bloqueado.
    void release_buffer(Buffer<Ethernet::Frame> * buf) {
        if (buf) {
            buf->clear();
            sem_post(&_free_sem);
        }
    }

private:
    Buffer<Ethernet::Frame> _buffer[POOL_SIZE];
    sem_t                   _free_sem;   // inicializado com POOL_SIZE
    void _open(const std::string & iface);
    void _close();
    int               _fd;
    int               _ifindex;
    Ethernet::Address _mac;
};