#pragma once
#include "so2_semaphore.h"
#include "list.h"

// ── Conditional (NIC → Protocol, chave = EtherType) ──────────────────────────

template<typename D, typename C = void>
class Conditional_Data_Observer;

template<typename D, typename C = void>
class Conditionally_Data_Observed {
public:
    typedef Conditional_Data_Observer<D, C> Observer;
    void attach(Observer * obs, C c) { _observers.insert(obs, c); }
    void detach(Observer * obs, C)   { _observers.remove(obs); }
    bool notify(C c, D * d) {
        bool notified = false;
        for (auto & e : _observers)
            if (e.rank() == c) { e.update(c, d); notified = true; }
        return notified;
    }
private:
    Ordered_List<Observer, C> _observers;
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

    void update(C, D * d) { _data.insert(d); _semaphore.v(); }
    void update(D * d) { _data.insert(d); _semaphore.v(); }

    // Bloqueia até um dado chegar (sem timeout — uso normal).
    D * updated() { _semaphore.p(); return _data.remove(); }

    // Tenta receber em até `ms` ms; retorna nullptr se timeout.
    // Usado pela app para poder encerrar a rx_thread limpo.
    D * updated_timed(int ms) {
        if (!_semaphore.p_timed(ms)) return nullptr;
        return _data.remove();
    }

private:
    Semaphore _semaphore;
    List<D>   _data;
};