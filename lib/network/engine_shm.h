#pragma once
#include "ethernet.h"
#include "shm_layout.h"
#include "../core/buffer.h"
#include <sys/shm.h>
#include <sys/sem.h>
#include <string>

// semaphore union required by semctl
union semun {
    int              val;
    struct semid_ds* buf;
    unsigned short*  array;
};

class Engine_Shm {
public:
    explicit Engine_Shm(const std::string & key_path = "/tmp/so2_shm", uint16_t port = 0, bool creator = false);
    ~Engine_Shm();

    int send(const Ethernet::Frame & frame, unsigned int payload_size);
    int receive(Ethernet::Frame & frame);
    bool wait_for_data();

    int fd() const { return -1; }  // fd no existe en SHM — retorna -1 para que NIC lo maneje
    bool valid() const { return _layout != nullptr; }
    const Ethernet::Address & mac() const { return _mac; }

    Buffer<Ethernet::Frame> * get_free_buffer();

    bool is_mine(Buffer<Ethernet::Frame> * buf) const;

    void wake_up();

private:
    int               _shmid;
    ShmLayout *       _layout;
    uint32_t          _local_read_idx;
    Ethernet::Address _mac;
    bool              _creator;
};