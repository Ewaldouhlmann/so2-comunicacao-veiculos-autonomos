#pragma once

#include "message.h"
#include "spatial_utils.h"
#include <cstdio>
#include <map>
#include <mutex>
#include <string>

class PositionTracker {
public:
    void update(const Origin& o) {
        std::lock_guard<std::mutex> lock(_mutex);
        _last_known[mac_to_string(o.mac)] = o;
    }

    bool get(const std::string& mac_str, Origin& out) {
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _last_known.find(mac_str);
        if (it == _last_known.end()) return false;
        out = it->second;
        return true;
    }

    // Imprime tabela de posições conhecidas com quadrante relativo a self.
    void print_all(const Origin& self) const {
        std::lock_guard<std::mutex> lock(_mutex);
        for (const auto& entry : _last_known) {
            const Origin& other = entry.second;
            Quadrant q   = quadrant_of(self, other);
            double   dist = distance_of(self, other);
            std::printf("[PositionTracker] VM%d: pos=(%d,%d) quadrante=%s dist=%.0fm\n",
                        (int)other.mac[4], other.x, other.y,
                        quadrant_short_name(q), dist);
        }
    }

    int count() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return (int)_last_known.size();
    }

private:
    static std::string mac_to_string(const uint8_t mac[6]) {
        char buf[18];
        std::snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return std::string(buf);
    }

    static const char* quadrant_short_name(Quadrant q) {
        switch (q) {
            case Q11: return "NE";
            case Q01: return "NW";
            case Q10: return "SE";
            case Q00: return "SW";
            default:  return "?";
        }
    }

    mutable std::mutex _mutex;
    std::map<std::string, Origin> _last_known;
};