#pragma once
#include <cstring>
#include <atomic>

template<typename T>
class Buffer {
public:
    Buffer() : _in_use(false) { }

    T & data()             { return _frame; }
    const T & data() const { return _frame; }

    bool in_use() const    { return _in_use.load(std::memory_order_acquire); }
    bool empty() const     { return !in_use(); }

    void use() { 
        _in_use.store(true, std::memory_order_release); 
    }

    void clear() { 
        _in_use.store(false, std::memory_order_release);
    }
    void lock()   { use(); }
    void unlock() { clear(); }

private:
    T _frame;
    std::atomic<bool> _in_use; // Cambio crítico para evitar Race Conditions
};