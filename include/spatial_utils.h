#pragma once
#include <cstdio>
#include <cmath>

struct Origin {
    uint8_t  mac[6];   
    int32_t  x;        
    int32_t  y;        
} __attribute__((packed)); // 6 + 4 + 4 = 14 bytes

// ── Cuadrantes ────────────────────────────────────────────────────────────────
// Coordenadas relativas al receptor:
//   Q00 = x<0, y<0  (SW)
//   Q01 = x<0, y>=0 (NW)
//   Q10 = x>=0, y<0 (SE)
//   Q11 = x>=0, y>=0 (NE)

enum Quadrant { Q00, Q01, Q10, Q11 };

static const char* quadrant_name(Quadrant q) {
    switch(q) {
        case Q00: return "Q00 (SW)";
        case Q01: return "Q01 (NW)";
        case Q10: return "Q10 (SE)";
        case Q11: return "Q11 (NE)";
        default:  return "UNKNOWN";
    }
}

static Quadrant quadrant_of(const Origin& self, const Origin& other) {
    // Posición relativa de other respecto a self
    int32_t dx = other.x - self.x;
    int32_t dy = other.y - self.y;

    if (dx >= 0 && dy >= 0) return Q11;  // NE
    if (dx <  0 && dy >= 0) return Q01;  // NW
    if (dx >= 0 && dy <  0) return Q10;  // SE
    return Q00;                           // SW
}

static double distance_of(const Origin& a, const Origin& b) {
    double dx = (double)(b.x - a.x);
    double dy = (double)(b.y - a.y);
    return std::sqrt(dx*dx + dy*dy);
}