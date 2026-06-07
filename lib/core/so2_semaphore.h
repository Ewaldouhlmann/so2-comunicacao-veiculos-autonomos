#pragma once
#include <pthread.h>
#include <cerrno>

// Semáforo POSIX com suporte a p() com timeout.
// p()      — bloqueia até count > 0 (sem limite de tempo)
// p_timed(ms) — bloqueia no máximo `ms` milissegundos; retorna true se adquiriu
// v()      — incrementa e sinaliza
class Semaphore {
public:
    explicit Semaphore(int initial = 0) : _count(initial) {
        pthread_mutex_init(&_mutex, nullptr);
        pthread_cond_init(&_cond, nullptr);
    }
    ~Semaphore() {
        pthread_mutex_destroy(&_mutex);
        pthread_cond_destroy(&_cond);
    }
    Semaphore(const Semaphore &) = delete;
    Semaphore & operator=(const Semaphore &) = delete;

    void p() {
        pthread_mutex_lock(&_mutex);
        while (_count == 0)
            pthread_cond_wait(&_cond, &_mutex);
        --_count;
        pthread_mutex_unlock(&_mutex);
    }

    // Tenta adquirir em até `ms` milissegundos.
    // Retorna true se adquiriu, false se timeout.
    bool p_timed(int ms) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec  += ms / 1000;
        ts.tv_nsec += (long)(ms % 1000) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }

        pthread_mutex_lock(&_mutex);
        while (_count == 0) {
            int rc = pthread_cond_timedwait(&_cond, &_mutex, &ts);
            if (rc == ETIMEDOUT) { pthread_mutex_unlock(&_mutex); return false; }
        }
        --_count;
        pthread_mutex_unlock(&_mutex);
        return true;
    }

    void v() {
        pthread_mutex_lock(&_mutex);
        ++_count;
        pthread_cond_signal(&_cond);
        pthread_mutex_unlock(&_mutex);
    }

private:
    int             _count;
    pthread_mutex_t _mutex;
    pthread_cond_t  _cond;
};