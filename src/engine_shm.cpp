#include "../lib/network/engine_shm.h"
#include <cstring>
#include <cstdio>
#include <unistd.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <thread>
#include <chrono>
#include <new>

Engine_Shm::Engine_Shm(const std::string & key_path, uint16_t port, bool creator)
    : _shmid(-1), _layout(nullptr), _creator(creator), _local_read_idx(0)
{
    key_t key = ftok(key_path.c_str(), 'X');

    if (creator) {
        _shmid = shmget(key, sizeof(ShmLayout), IPC_CREAT | 0666);
    } else {
        _shmid = shmget(key, sizeof(ShmLayout), 0666);
    }

    _layout = static_cast<ShmLayout *>(shmat(_shmid, nullptr, 0));
    
    if (creator) {
        new (_layout) ShmLayout();
        _layout->write_idx.store(0);

        pthread_mutexattr_t mattr;
        pthread_mutexattr_init(&mattr);
        pthread_mutexattr_setpshared(&mattr, PTHREAD_PROCESS_SHARED);
        pthread_mutex_init(&_layout->mutex, &mattr);
        pthread_mutexattr_destroy(&mattr);

        pthread_condattr_t cattr;
        pthread_condattr_init(&cattr);
        pthread_condattr_setpshared(&cattr, PTHREAD_PROCESS_SHARED);
        pthread_cond_init(&_layout->cond, &cattr);
        pthread_condattr_destroy(&cattr);
    }

    // Registrar como lector
    pthread_mutex_lock(&_layout->mutex);
    _local_read_idx = _layout->write_idx.load();
    pthread_mutex_unlock(&_layout->mutex);

    // MAC Virtual...
    // 1. Obtener el VM_ID desde la interfaz de red (eth0 o la que uses)
    uint8_t discovered_vm_id = 0;
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock >= 0) {
        struct ifreq ifr;
        std::strncpy(ifr.ifr_name, "eth0", IFNAMSIZ); // Nombre de la NIC en QEMU
        if (ioctl(sock, SIOCGIFHWADDR, &ifr) == 0) {
            // Extraemos el byte 4 de la MAC de QEMU
            discovered_vm_id = (uint8_t)ifr.ifr_hwaddr.sa_data[4];
        }
        close(sock);
    }

    // 2. Configurar la MAC Virtual de este componente
    std::memset(_mac.bytes, 0, 6);
    _mac.bytes[0] = 0x02;
    _mac.bytes[4] = discovered_vm_id;                 // El ID de la VM detectado
    _mac.bytes[5] = (uint8_t)(port % 256);            // El PID del componente
}

Engine_Shm::~Engine_Shm() {
    if (_layout) shmdt(_layout);
    if (_creator) {
        if (_shmid >= 0) shmctl(_shmid, IPC_RMID, nullptr);
    }
}


int Engine_Shm::send(const Ethernet::Frame & frame, unsigned int payload_size) {
    if (!_layout) return -1;

    uintptr_t frame_addr = reinterpret_cast<uintptr_t>(&frame);
    uintptr_t pool_addr = reinterpret_cast<uintptr_t>(_layout->buffer_pool);
    int buf_idx = (frame_addr - pool_addr) / sizeof(Buffer<Ethernet::Frame>);
    if (buf_idx < 0 || buf_idx >= 256) return -1;

    pthread_mutex_lock(&_layout->mutex);
    
    uint32_t idx = _layout->write_idx.load() % SHM_SLOTS;
    ShmMessage & msg = _layout->messages[idx];
    msg.buffer_idx = (uint16_t)buf_idx;
    msg.size       = (uint16_t)(14 + payload_size);
    _layout->write_idx.fetch_add(1);
    
    pthread_cond_broadcast(&_layout->cond);
    pthread_mutex_unlock(&_layout->mutex);

    // printf("Engine_Shm::send: dst=%02X:%02X:%02X:%02X:%02X:%02X src=%02X:%02X:%02X:%02X:%02X:%02X proto=0x%04X payload_size=%u\n",
    //        frame.dst().bytes[0], frame.dst().bytes[1], frame.dst().bytes[2],
    //        frame.dst().bytes[3], frame.dst().bytes[4], frame.dst().bytes[5],
    //        frame.src().bytes[0], frame.src().bytes[1], frame.src().bytes[2],
    //        frame.src().bytes[3], frame.src().bytes[4], frame.src().bytes[5],
    //        frame.protocol(), payload_size);

    return (int)msg.size;
}

int Engine_Shm::receive(Ethernet::Frame & frame) {
    if (!_layout) return 0;

    pthread_mutex_lock(&_layout->mutex);

    // Esperar mientras no haya mensajes nuevos para este lector
    while (_local_read_idx >= _layout->write_idx.load()) {
        pthread_cond_wait(&_layout->cond, &_layout->mutex);
    }

    uint32_t idx = _local_read_idx % SHM_SLOTS;
    ShmMessage & msg = _layout->messages[idx];

    _local_read_idx++;

    pthread_mutex_unlock(&_layout->mutex);

    Buffer<Ethernet::Frame> & shared_buf = _layout->buffer_pool[msg.buffer_idx];
    std::memcpy(&frame, &shared_buf.data(), 16 + (msg.size - 14));

    // printf("Engine_Shm::receive: dst=%02X:%02X:%02X:%02X:%02X:%02X src=%02X:%02X:%02X:%02X:%02X:%02X proto=0x%04X payload_size=%d\n",
    //        frame.dst().bytes[0], frame.dst().bytes[1], frame.dst().bytes[2],
    //        frame.dst().bytes[3], frame.dst().bytes[4], frame.dst().bytes[5],
    //        frame.src().bytes[0], frame.src().bytes[1], frame.src().bytes[2],
    //        frame.src().bytes[3], frame.src().bytes[4], frame.src().bytes[5],
    //        frame.protocol(), msg.size - 14);

    if (std::memcmp(frame._src.bytes, _mac.bytes, 6) == 0)
        return 0;

    return (int)(msg.size - 14);
}

Buffer<Ethernet::Frame> * Engine_Shm::get_free_buffer() {
    if (!_layout) return nullptr;
    static std::atomic<uint32_t> next_alloc_idx{0};
    uint32_t idx = next_alloc_idx.fetch_add(1) % SHM_SLOTS;
    Buffer<Ethernet::Frame> * buf = &(_layout->buffer_pool[idx]);
    buf->clear();
    return buf;
}

bool Engine_Shm::is_mine(Buffer<Ethernet::Frame> * buf) const {
    if (!_layout) return false;
    return (buf >= &_layout->buffer_pool[0] && buf <= &_layout->buffer_pool[255]);
}

void Engine_Shm::wake_up() {
    pthread_mutex_lock(&_layout->mutex);
    pthread_cond_broadcast(&_layout->cond);
    pthread_mutex_unlock(&_layout->mutex);
}