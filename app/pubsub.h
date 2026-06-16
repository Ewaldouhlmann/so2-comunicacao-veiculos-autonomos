#pragma once
#include <cstdint>
#include <cstring>

// ── TEDSType — identificadores de dado baseados em IEEE 1451 TEDS ─────────────
//
// Cada código identifica inequivocamente a natureza de um dado trafegado
// nas mensagens Interest e Response do modelo publish-subscribe.
//
// Codificação simplificada (32 bits):
//   bits 31-16 → categoria (0x0001 = localização, 0x0002 = movimento)
//   bits 15-0  → subcategoria
//
enum class TEDSType : uint32_t {
    POSITION = 0x00010001,  // (x, y) em metros — int32_t x2
    QUADRANT = 0x00010002,  // quadrante binário — char[4] ("11","01","10","00")
    VELOCITY = 0x00020001,  // velocidade estimada — float metros/s
};

// ── InterestMsg — mensagem de interesse (broadcast) ───────────────────────────
//
// Serializado no campo _data[] de Message.
// I = {origin, timestamp, type, period}
//   type   → TEDSType que o consumidor quer receber
//   period → intervalo desejado entre Responses (microsegundos)
//
struct InterestMsg {
    uint32_t type;    // TEDSType
    uint64_t period;  // us entre respostas
} __attribute__((packed)); // 12 bytes

// ── ResponseMsg — mensagem de resposta (broadcast) ───────────────────────────
//
// Serializado no campo _data[] de Message.
// R = {origin, timestamp, type, value}
//   type  → TEDSType que este Response carrega
//   value → payload do valor (16 bytes, interpretação depende do type)
//
//   Layout de value por tipo:
//     POSITION: value[0..3]=x (int32_t LE), value[4..7]=y (int32_t LE)
//     QUADRANT: value[0..1]="11"|"01"|"10"|"00", value[2]='\0'
//     VELOCITY: value[0..3]=m/s (float LE)
//
struct ResponseMsg {
    uint32_t type;      // TEDSType
    uint8_t  value[16]; // payload (tamanho fixo para serialização simples)
} __attribute__((packed)); // 20 bytes

// ── Helpers de serialização ───────────────────────────────────────────────────

inline void response_set_position(ResponseMsg& r, int32_t x, int32_t y) {
    r.type = static_cast<uint32_t>(TEDSType::POSITION);
    memcpy(r.value + 0, &x, 4);
    memcpy(r.value + 4, &y, 4);
}

inline void response_get_position(const ResponseMsg& r, int32_t& x, int32_t& y) {
    memcpy(&x, r.value + 0, 4);
    memcpy(&y, r.value + 4, 4);
}

inline void response_set_quadrant(ResponseMsg& r, const char* quad) {
    r.type = static_cast<uint32_t>(TEDSType::QUADRANT);
    memset(r.value, 0, sizeof(r.value));
    strncpy(reinterpret_cast<char*>(r.value), quad, 4);
}

inline const char* response_get_quadrant(const ResponseMsg& r) {
    return reinterpret_cast<const char*>(r.value);
}

inline void response_set_velocity(ResponseMsg& r, float mps) {
    r.type = static_cast<uint32_t>(TEDSType::VELOCITY);
    memset(r.value, 0, sizeof(r.value));
    memcpy(r.value, &mps, 4);
}

inline float response_get_velocity(const ResponseMsg& r) {
    float v; memcpy(&v, r.value, 4); return v;
}

// ── CancelMsg — cancelamento de interesse (broadcast) ────────────────────────
//
// Enviada pelo CONSUMER ao encerrar (stop()) para notificar PRODUCERs que
// podem parar de enviar Responses para ele.
// O campo period=0 distingue Cancel de Interest normal (period>0).
// Tamanho idêntico ao InterestMsg (12 bytes) — o PRODUCER diferencia pelo
// campo period: period==0 → Cancel; period>0 → Interest.
//
//   CancelMsg cm{};
//   cm.type   = static_cast<uint32_t>(TEDSType::POSITION);
//   cm.period = 0;  // ← período zero sinaliza cancelamento
//
// Nota: usa a mesma struct InterestMsg; CancelMsg é apenas um alias semântico.
using CancelMsg = InterestMsg;  // period==0 indica cancelamento

// ── Nome legível do tipo para logs ────────────────────────────────────────────

inline const char* teds_type_name(TEDSType t) {
    switch (t) {
        case TEDSType::POSITION: return "POSITION";
        case TEDSType::QUADRANT: return "QUADRANT";
        case TEDSType::VELOCITY: return "VELOCITY";
        default:                 return "UNKNOWN";
    }
}

inline const char* teds_type_name(uint32_t raw) {
    return teds_type_name(static_cast<TEDSType>(raw));
}