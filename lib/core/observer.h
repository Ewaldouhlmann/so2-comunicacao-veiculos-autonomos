#pragma once
#include "so2_semaphore.h"
#include "list.h"
#include <mutex>

// ── Conditional (NIC → Protocol, chave = EtherType) ──────────────────────────

template<typename D, typename C = void>
class Conditional_Data_Observer;

template<typename D, typename C = void>
class Conditionally_Data_Observed {
public:
    typedef Conditional_Data_Observer<D, C> Observer;
    void attach(Observer * obs, C c) {
        std::lock_guard<std::mutex> lk(_mutex);
        _observers.insert(obs, c);
    }
    void detach(Observer * obs, C c) {
        std::lock_guard<std::mutex> lk(_mutex);
        _observers.remove(obs);
    }
    bool notify(C c, D * d) {
        std::lock_guard<std::mutex> lk(_mutex);
        bool notified = false;
        for (auto & e : _observers)
            if (e.rank() == c) { e.update(c, d); notified = true; }
        return notified;
    }
private:
    Ordered_List<Observer, C> _observers;
    std::mutex                _mutex;
};

template<typename D, typename C>
class Conditional_Data_Observer {
public:
    virtual void update(C c, D * d) = 0;
    virtual ~Conditional_Data_Observer() = default;
};

// ── Concurrent (Protocol → Communicator, chave = porta) ──────────────────────

template<typename D, typename C = void>
class Concurrent_Observer;

template<typename D, typename C = void>
class Concurrent_Observed {
public:
    void attach(Concurrent_Observer<D, C> * o, C c) { _observers.insert(o, c); }
    void detach(Concurrent_Observer<D, C> * o, C)   { _observers.remove(o); }
    bool notifyAll(D * d) {
        bool notified = false;
        for (auto & e : _observers) {
            e.update(d); 
            notified = true;
        }
        return notified;
    }
    bool notify(C c, D * d) {
        bool notified = false;
        for (auto & e : _observers)
            if (e.rank() == c) { 
                e.update(c, d); 
                notified = true; 
            }
        return notified;
    }
private:
    Ordered_List<Concurrent_Observer<D, C>, C> _observers;
};

template<typename D, typename C>
class Concurrent_Observer {
public:
    Concurrent_Observer() : _semaphore(0) {}

    // update() é chamado por múltiplos hilos rx (SHM + Socket) — mutex obrigatório.
    void update(C, D * d) {
        { std::lock_guard<std::mutex> lk(_mutex); _data.insert(d); }
        _semaphore.v();
    }
    void update(D * d) {
        { std::lock_guard<std::mutex> lk(_mutex); _data.insert(d); }
        _semaphore.v();
    }

    D * updated() {
        _semaphore.p();
        std::lock_guard<std::mutex> lk(_mutex);
        return _data.remove();
    }

    D * updated_timed(int ms) {
        if (!_semaphore.p_timed(ms)) return nullptr;
        std::lock_guard<std::mutex> lk(_mutex);
        return _data.remove();
    }

private:
    Semaphore  _semaphore;
    std::mutex _mutex;
    List<D>    _data;
};