#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>

struct Origin {
    uint8_t mac[6];
    int32_t x;
    int32_t y;
} __attribute__((packed)); // 14 bytes

// Quadrantes: 11=x>=0,y>=0  01=x<0,y>=0  10=x>=0,y<0  00=x<0,y<0
enum Quadrant { QD00, QD01, QD10, QD11 };

static const char* quadrant_name(Quadrant q) {
    switch (q) {
        case QD00: return "00"; case QD01: return "01";
        case QD10: return "10"; case QD11: return "11";
        default:   return "??";
    }
}

static Quadrant quadrant_of(const Origin& self, const Origin& other) {
    int32_t dx = other.x - self.x, dy = other.y - self.y;
    if (dx >= 0 && dy >= 0) return QD11;
    if (dx <  0 && dy >= 0) return QD01;
    if (dx >= 0 && dy <  0) return QD10;
    return QD00;
}

static Quadrant get_quadrant(const Origin& o) {
    if (o.x >= 0 && o.y >= 0) return QD11;
    if (o.x <  0 && o.y >= 0) return QD01;
    if (o.x >= 0 && o.y <  0) return QD10; 
    return QD00;  
}

static double distance_of(const Origin& a, const Origin& b) {
    double dx = b.x-a.x, dy = b.y-a.y;
    return std::sqrt(dx*dx+dy*dy);
}

// Lê /proc/so2_location (escrito pelo módulo kernel)
class LocationManager {
public:
    static bool read(int32_t* x, int32_t* y) {
        FILE* f = fopen("/proc/so2_location", "r");
        if (!f) { *x=0; *y=0; return false; }
        int r = fscanf(f, "x=%d y=%d", x, y);
        fclose(f);
        if (r < 2) { *x=0; *y=0; return false; }
        return true;
    }
};

class PositionTracker {
public:
    void update(const Origin& o) {
        std::lock_guard<std::mutex> lk(_mu);
        _table[_key(o.mac)] = o;
    }
    int count() const {
        std::lock_guard<std::mutex> lk(_mu);
        return (int)_table.size();
    }
    void print_all(const Origin& self) const {
        std::lock_guard<std::mutex> lk(_mu);
        for (auto& [k, o] : _table)
            printf("  VM%d pos=(%d,%d) quad=%s dist=%.0fm\n",
                   (int)o.mac[4], o.x, o.y,
                   quadrant_name(quadrant_of(self, o)), distance_of(self, o));
    }
private:
    mutable std::mutex _mu;
    std::map<std::string, Origin> _table;
    static std::string _key(const uint8_t mac[6]) {
        char buf[18];
        snprintf(buf,sizeof(buf),"%02x:%02x:%02x:%02x:%02x:%02x",
                 mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
        return buf;
    }
};
