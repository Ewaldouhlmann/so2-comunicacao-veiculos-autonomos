#pragma once

#include "nic.h"
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <thread>
#include <atomic>
#include <semaphore.h>

template <typename EngineT>
class NIC_Socket : public NIC, private EngineT
{
public:
    typedef NIC::Buffer_t   Buffer_t;
    typedef NIC::Address    Address;
    

    NIC_Socket(const std::string & iface = "eth0")
        : EngineT(iface), _running(true)
    {
        Ethernet::address(EngineT::mac());

        sem_init(&_rx_sem, 0, 0);

        int fd = EngineT::fd();
        if (fd >= 0) {
            fcntl(fd, F_SETOWN, getpid());
            int flags = fcntl(fd, F_GETFL, 0);
            fcntl(fd, F_SETFL, flags | O_ASYNC | O_NONBLOCK);

            struct sigaction sa{};
            sa.sa_handler = &_interrupt_handler;
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = SA_RESTART;
            sigaction(SIGIO, &sa, nullptr);
        }

        // rx_thread em loop:
        // 1. Aguarda sem_wait(&_rx_sem) - bloqueado até sinal SIGIO
        // 2. Handler SIGIO faz sem_post() (signal-safe)
        // 3. rx_thread acorda e chama _handle_rx()
        // 4. _handle_rx() drena TODOS os frames disponíveis (recv até EAGAIN)
        // 5. Retorna ao sem_wait() e aguarda próximo frame
        _rx_thread = std::thread([this]() {
            while (_running) {
                if (sem_wait(&_rx_sem) == 0) {
                    if (!_running) break;
                    this->_handle_rx();
                }
            }
        });
    }

    ~NIC_Socket() {
        _running = false;
        sem_post(&_rx_sem);

        if (_rx_thread.joinable())
            _rx_thread.join();

        sem_destroy(&_rx_sem);
        
        fcntl(EngineT::fd(), F_SETFL,
            fcntl(EngineT::fd(), F_GETFL, 0) & ~O_ASYNC); 
    }

    int send(Buffer_t * buf) {
        if (!buf) return -1;

        unsigned int size = buf->data().size();
        int r = EngineT::send(buf->data(), size);

        if (r > 0) {
            this->_statistics.tx_packets++;
            this->_statistics.tx_bytes += size;
        }

        // F3: usa release_buffer para devolver o semáforo (backpressure)
        EngineT::release_buffer(buf);
        return r;
    }

    // F3: sobrescreve NIC::free() para devolver semáforo ao pool
    void free(Buffer_t * buf) {
        EngineT::release_buffer(buf);
    }

    bool is_mine(Buffer_t * buf) {
        return EngineT::is_mine(buf);
    }
     
    Address nic_mac() const { 
        return EngineT::mac(); 
    }

protected:
    Buffer_t * get_free_buffer() override {
        return EngineT::get_free_buffer();
    }

private:
    // Handler de sinal SIGIO: acordar a rx_thread quando há dados no socket.
    // Faz apenas UM sem_post() por sinal, garantindo que a rx_thread acorde
    // e drene TODOS os frames disponíveis em _handle_rx() (evita wakeups espúrios).
    static void _interrupt_handler(int) {
        sem_post(&_rx_sem);
    }

    void _handle_rx() {
        // Drena TODOS os frames disponíveis no socket em cada acordada.
        // O socket está em modo non-blocking, então recv() retorna EAGAIN
        // quando não há mais dados disponíveis — nesse caso encerramos.
        // Isto garante propagação imediata: sem wakeups espúrias e sem
        // iterações extras que pudessem retornar 0 antes de drenar tudo.
        
        Buffer_t * buf = nullptr;
        int n = 0;

        while (true) {
            buf = get_free_buffer();   // bloqueia se pool cheio (F3 backpressure)
            if (!buf) break;

            n = EngineT::receive(buf->data());

            // recv() retorna:
            if (n <= 0) {
                EngineT::release_buffer(buf);   // F3: devolve semáforo
                break;
            }

            const Address & dst = buf->data().dst();
            const Address & src = buf->data().src();
            (void)dst; (void)src;

            buf->data().size(static_cast<uint16_t>(n));
            buf->use();

            _statistics.rx_packets++;
            _statistics.rx_bytes += n;

            if (!this->notify(buf->data().protocol(), buf))
                EngineT::release_buffer(buf);   // F3: sem observador, devolve semáforo
        }
    }

    std::thread _rx_thread;
    std::atomic<bool> _running;
    static inline sem_t _rx_sem;
};