#pragma once
#include <vector>
#include <algorithm>

template<typename T>
class List {
public:
    void insert(T * item) { _items.push_back(item); }
    T * remove() {
        if (_items.empty()) return nullptr;
        T * item = _items.front();
        _items.erase(_items.begin());
        return item;
    }
    bool empty() const { return _items.empty(); }
private:
    std::vector<T *> _items;
};

template<typename T, typename C>
struct Ordered_Element {
    T * obj;
    C   rank_val;
    C   rank() const { return rank_val; }
    template<typename D>
    void update(C c, D * d) { obj->update(c, d); }
    template<typename D>
    void update(D * d) { obj->update(d); }
};

template<typename T, typename C>
class Ordered_List {
public:
    using Element = Ordered_Element<T, C>;
    void insert(T * item, C rank) {
        Element e{item, rank};
        auto it = std::lower_bound(_items.begin(), _items.end(), e,
            [](const Element & a, const Element & b){ return a.rank_val < b.rank_val; });
        _items.insert(it, e);
    }
    void remove(T * item) {
        _items.erase(std::remove_if(_items.begin(), _items.end(),
            [item](const Element & e){ return e.obj == item; }), _items.end());
    }
    typename std::vector<Element>::iterator begin() { return _items.begin(); }
    typename std::vector<Element>::iterator end()   { return _items.end(); }
private:
    std::vector<Element> _items;
};