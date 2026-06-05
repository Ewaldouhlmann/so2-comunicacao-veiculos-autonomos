#include <string>
// test_nic_loopback.cpp
// Testa Protocol + Communicator usando uma NIC loopback em memória
// (sem socket real, sem sudo). Valida o ciclo completo de send → receive.

#include "nic.h"
#include "protocol.h"
#include "communicator.h"
#include "message.h"
#include <cstdio>
#include <cstring>
#include <queue>
#include <mutex>
#include <thread>
#include <chrono>
#include <semaphore.h>
#include <time.h>

// ── LoopbackEngine ────────────────────────────────────────────────────────────
class LoopbackEngine {
public:
    static const unsigned int POOL_SIZE = 64;

    explicit LoopbackEngine(const std::string & = std::string{}) {
        static const uint8_t MAC[6] = {0x02,0x00,0x00,0x00,0x00,0x01};
        std::memcpy(_mac.bytes, MAC, 6);
        sem_init(&_free_sem, 0, POOL_SIZE);
        sem_init(&_rx_ready, 0, 0);
    }
    ~LoopbackEngine() { sem_destroy(&_free_sem); sem_destroy(&_rx_ready); }

    const Ethernet::Address & mac() const { return _mac; }
    int fd() const { return -1; }

    int send(const Ethernet::Frame & f, unsigned int size) {
        if (size > 0) {
            std::lock_guard<std::mutex> lk(_mtx);
            Entry e; e.frame = f; e.size = size;
            _queue.push(e);
        }
        sem_post(&_rx_ready);
        return (int)size;
    }

    int receive(Ethernet::Frame & f) {
        std::lock_guard<std::mutex> lk(_mtx);
        if (_queue.empty()) return 0;
        Entry e = _queue.front(); _queue.pop();
        f = e.frame;
        return (int)e.size;
    }

    Buffer<Ethernet::Frame> * get_free_buffer() {
        sem_wait(&_free_sem);
        for (unsigned int i = 0; i < POOL_SIZE; i++)
            if (_pool[i].empty()) return &_pool[i];
        sem_post(&_free_sem);
        return nullptr;
    }

    void release_buffer(Buffer<Ethernet::Frame> * buf) {
        if (buf) { buf->clear(); sem_post(&_free_sem); }
    }

    bool wait_rx() {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50000000L; // 50ms
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        return sem_timedwait(&_rx_ready, &ts) == 0;
    }

private:
    struct Entry { Ethernet::Frame frame; unsigned int size; };
    Ethernet::Address   _mac;
    std::queue<Entry>   _queue;
    std::mutex          _mtx;
    Buffer<Ethernet::Frame> _pool[POOL_SIZE];
    sem_t               _free_sem;
    sem_t               _rx_ready;
};

// ── NIC_Loopback ──────────────────────────────────────────────────────────────
class NIC_Loopback : public NIC, private LoopbackEngine {
public:
    typedef NIC::Buffer_t Buffer_t;
    typedef NIC::Address  Address;

    NIC_Loopback(const std::string & iface = std::string{})
        : LoopbackEngine(iface), _running(true)
    {
        Ethernet::address(LoopbackEngine::mac());
        _rx_thread = std::thread([this]() {
            while (_running) {
                LoopbackEngine::wait_rx();
                _handle_rx();
            }
        });
    }

    ~NIC_Loopback() {
        _running = false;
        LoopbackEngine::send(Ethernet::Frame{}, 0); // kick
        if (_rx_thread.joinable()) _rx_thread.join();
    }

    int send(Buffer_t * buf) {
        if (!buf) return -1;
        unsigned int sz = buf->data().size();
        int r = LoopbackEngine::send(buf->data(), sz);
        if (r > 0) { _statistics.tx_packets++; _statistics.tx_bytes += sz; }
        LoopbackEngine::release_buffer(buf);
        return r;
    }

    void free(Buffer_t * buf) { LoopbackEngine::release_buffer(buf); }
    bool is_mine(Buffer_t *) const { return true; }

protected:
    Buffer_t * get_free_buffer() override { return LoopbackEngine::get_free_buffer(); }

private:
    void _handle_rx() {
        while (true) {
            Buffer_t * buf = get_free_buffer();
            if (!buf) break;
            int n = LoopbackEngine::receive(buf->data());
            if (n <= 0) { LoopbackEngine::release_buffer(buf); break; }
            buf->data().size(static_cast<uint16_t>(n));
            buf->use();
            _statistics.rx_packets++;
            _statistics.rx_bytes += n;
            if (!this->notify(buf->data().protocol(), buf))
                LoopbackEngine::release_buffer(buf);
        }
    }
    std::thread       _rx_thread;
    std::atomic<bool> _running;
};

using Proto_t = Protocol<NIC_Loopback, NIC_Loopback>;
using Comm_t  = Communicator<Proto_t>;

static int passed = 0, failed = 0;
static void check(const char * label, bool cond) {
    if (cond) { printf("  ✓ %s\n", label); passed++; }
    else       { printf("  ✗ %s\n", label); failed++; }
}

static int wait_receive(Comm_t & comm, Ethernet::Address & src, Message & msg, int ms = 500) {
    int r = 0;
    for (int i = 0; i < ms / 10 && r <= 0; i++) {
        r = comm.receive(&src, &msg);
        if (r <= 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return r;
}

static void test_send_receive_message() {
    printf("\n[1] Envio e recebimento de mensagem\n");
    NIC_Loopback nic;
    Proto_t      proto(nullptr, &nic);
    Comm_t       comm(&proto, 5000);

    const char * text = "ola mundo";
    Message out(text, (unsigned int)strlen(text));
    // Timestamp is automatically captured by Communicator::send() via ClockManager
    int sent = comm.send(&out);
    check("send() retorna > 0", sent > 0);

    Message in; Ethernet::Address src;
    int received = wait_receive(comm, src, in);
    check("receive() retorna > 0", received > 0);
    if (received > 0)
        check("conteúdo correto", memcmp(in.data(), text, strlen(text)) == 0);
}

static void test_multiple_messages() {
    printf("\n[2] Múltiplas mensagens na mesma porta\n");
    NIC_Loopback nic;
    Proto_t      proto(nullptr, &nic);
    Comm_t       comm(&proto, 5000);

    const char * msgs[] = {"msg1", "msg2", "msg3"};
    for (auto & m : msgs) {
        Message out(m, (unsigned int)strlen(m));
        comm.send(&out);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    int rx = 0;
    for (int attempt = 0; attempt < 30 && rx < 3; attempt++) {
        Message in; Ethernet::Address src;
        int r = wait_receive(comm, src, in, 200);
        if (r > 0) rx++;
    }
    check("recebeu 3 mensagens", rx == 3);
}

static void test_timestamp_preserved() {
    printf("\n[3] Timestamp automatically captured and preserved after send/receive\n");
    NIC_Loopback nic;
    Proto_t      proto(nullptr, &nic);
    Comm_t       comm(&proto, 5001);

    Message out("ts_test", 7);
    // Timestamp is automatically captured by Communicator::send() via ClockManager
    long long ts_before_send = ClockManager::instance().now_us();
    comm.send(&out);

    Message in; Ethernet::Address src;
    int r = wait_receive(comm, src, in);
    check("receive() retorna > 0", r > 0);
    if (r > 0) {
        long long ts_received = in.timestamp();
        check("timestamp received >= timestamp_before_send", ts_received >= ts_before_send);
    }
}

static void test_statistics() {
    printf("\n[4] Estatísticas de TX\n");
    NIC_Loopback nic;
    Proto_t      proto(nullptr, &nic);
    Comm_t       comm(&proto, 5002);

    Message m1("hello world", 11);
    Message m2("hello",        5);
    Message m3("world",        5);
    comm.send(&m1);
    comm.send(&m2);
    comm.send(&m3);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const auto & s = nic.statistics();
    check("tx_packets == 3", s.tx_packets == 3);
    check("tx_bytes   >= 21", s.tx_bytes >= 21);
}

int main() {
    printf("=== test_loopback — sem socket real, sem sudo ===\n");
    test_send_receive_message();
    test_multiple_messages();
    test_timestamp_preserved();
    test_statistics();
    printf("\n─────────────────────────────────────────\n");
    printf("Resultado: %d ok | %d falha(s)\n", passed, failed);
    return (failed == 0) ? 0 : 1;
}
