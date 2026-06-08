#pragma once

#include "../network/nic.h"
#include "../core/buffer.h"
#include "../core/observer.h"
#include "../time/ptp_defs.h"
#include "../time/ptp_master.h"
#include "../time/ptp_slave.h"
#include "../../app/spatial.h"
#include <cstdint>
#include <cstring>
#include <cstdio>

// Layout do payload Ethernet: [ src_port(2) | dst_port(2) | timestamp_us(8) | dados... ]
struct ProtocolHeader {
    uint16_t src_port;
    uint16_t dst_port;
    uint64_t timestamp_us;
    Origin origin;
} __attribute__((packed)); // 2 + 2 + 8 + 14 = 26


// Protocol — camada de rede.
//   Recebe frames da NIC via update() (padrão Observer).
//   Não acessa o socket diretamente — isso é responsabilidade exclusiva da NIC.
template <typename NIC_Ext, typename NIC_Int>
class Protocol :
    public Conditional_Data_Observer<Buffer<Ethernet::Frame>, Ethernet::Protocol>,
    public Concurrent_Observed<Buffer<Ethernet::Frame>, uint16_t>
{
public:
    typedef uint16_t                              Port;
    typedef Buffer<Ethernet::Frame>               Buffer_t;
    typedef Ethernet::Address                     Address;
    typedef Concurrent_Observer<Buffer_t, Port>   Observer;

    static const Ethernet::Protocol ETHERTYPE   = 0x88B5;
    static const unsigned int       HEADER_SIZE = sizeof(ProtocolHeader);
    static const unsigned int       MAX_PAYLOAD = Ethernet::MTU - HEADER_SIZE;

explicit Protocol(NIC_Ext * ext, NIC_Int * inter)
    : _nic_ext(ext), _nic_int(inter)
{
    // Captura o MAC físico do socket (bytes[0]=0x00) antes que qualquer outra
    // construção sobrescreva Ethernet::address() com o MAC do SHM (bytes[0]=0x02).
    // Este MAC é usado como src nos frames enviados via nic_ext, permitindo que
    // o SHM rx thread distinga frames locais (0x02) de frames forwarded do socket (0x00).
    if (ext) _ext_hw_mac = ext->nic_mac();

    if (_nic_int) _nic_int->attach(this, ETHERTYPE);
    if (_nic_ext) {
        _nic_ext->attach(this, ETHERTYPE);
        _initialize_ptp();
    }
}

~Protocol() {
    if (_nic_int) _nic_int->detach(this, ETHERTYPE);
    if (_nic_ext) {
        _nic_ext->detach(this, ETHERTYPE);
        delete _ptp_master;
        delete _ptp_slave;
    }
}

    void attach(Observer * obs, Port port) {
        Concurrent_Observed<Buffer_t, Port>::attach(obs, port);
    }
    void detach(Observer * obs, Port port) {
        Concurrent_Observed<Buffer_t, Port>::detach(obs, port);
    }

    int send(const Address & dst_mac, Port src_port, Port dst_port,
            const void * data, unsigned int size, uint64_t timestamp_us = 0)
    {
        if (!data || size == 0 || size > MAX_PAYLOAD) return -1;

        Origin origin = _make_origin();
        
        // Caso externo: El destino está en otra VM y soy el gateway hago forwarding a red
        if (_nic_ext && !_is_local(dst_mac)) {

            Address dst_phs_mac = (dst_mac == Address::BROADCAST())
                            ? Address::BROADCAST()
                            : Address{0, 0, 0, 0, dst_mac.bytes[4], 0};
            // Usa o MAC físico (0x00...) como src para frames enviados via socket.
            // O SHM rx thread usa src.bytes[0]==0x00 para identificar frames
            // forwarded do socket e evitar re-broadcast (loop).
            Buffer_t * buf = _nic_ext->alloc(dst_phs_mac, _ext_hw_mac, ETHERTYPE, static_cast<unsigned int>(HEADER_SIZE + size));
            if (!buf) return -1;

            _fill_protocol_header(buf, src_port, dst_port, timestamp_us, origin, data, size);
            
            return _nic_ext->send(buf);

        } else { // Caso interno: El destino está en la misma VM o no soy gateway, envío a la SHM
            Buffer_t * buf = _nic_int->alloc(dst_mac, Ethernet::address(), ETHERTYPE, static_cast<unsigned int>(HEADER_SIZE + size));
            if (!buf) return -1;
            
            _fill_protocol_header(buf, src_port, dst_port, timestamp_us, origin, data, size);
            
            return _nic_int->send(buf);
        }
    }

    int unmarshal(Buffer_t * buf,
                  Address * src_mac, Port * src_port,
                  void * data, unsigned int size,
                  uint64_t * timestamp_us = nullptr,
                  Origin* origin = nullptr)
    {
        if (!buf) return -1;

        const Ethernet::Frame & f = buf->data();
        if (src_mac) *src_mac = f.src();

        const ProtocolHeader * hdr = reinterpret_cast<const ProtocolHeader *>(f.payload());
        if (src_port)     *src_port     = hdr->src_port;
        if (timestamp_us) *timestamp_us = hdr->timestamp_us;
        if (origin)       *origin       = hdr->origin;

        unsigned int total     = static_cast<unsigned int>(f.size());
        if (total <= HEADER_SIZE) return -1;
        unsigned int data_size = total - HEADER_SIZE;
        unsigned int copy_n    = (size < data_size) ? size : data_size;
        
        if (origin) {
        }

        memcpy(data, reinterpret_cast<const uint8_t *>(f.payload()) + HEADER_SIZE, copy_n);

        return static_cast<int>(copy_n);
    }

    void free(Buffer_t * buf) {
        if(!buf) return;

        if (_nic_int && _nic_int->is_mine(buf)) {
            _nic_int->free(buf);
        } else if (_nic_ext) {
            _nic_ext->free(buf);
        }
    }

    Address address() const {
        return _nic_int->address(); 
    }
    
    private:

    Origin _make_origin() const {
        Origin o{};
        memcpy(o.mac, address().bytes, 6);
        int32_t x = 0, y = 0;
        LocationManager::read(&x, &y);
        o.x = x;
        o.y = y;
        return o;
    }

    bool _is_local(const Address & dst) {
        if (_nic_int) {
            return dst.bytes[4] == _nic_int->address().bytes[4];
        }
        return false;
    }

    void _fill_protocol_header(Buffer_t * buf, Port sp, Port dp, uint64_t ts, const Origin& origin, const void* data, int sz) {
        uint8_t * base_ptr = reinterpret_cast<uint8_t *>(buf->data().payload());
        ProtocolHeader * hdr = reinterpret_cast<ProtocolHeader *>(base_ptr);
        hdr->src_port = sp;
        hdr->dst_port = dp;
        hdr->timestamp_us = ts;
        hdr->origin = origin;
        std::memcpy(base_ptr + HEADER_SIZE, data, sz);
        buf->data().size(static_cast<uint16_t>(HEADER_SIZE + sz));
    }
    
    bool _should_be_master(const Address & addr) {
        return addr.bytes[4] == 1; 
    }

    void _initialize_ptp() {
        _is_master = _should_be_master(_nic_int->address());
        if (_is_master) {
            _ptp_master = new PTPMaster<Protocol<NIC_Ext, NIC_Int>>(this);
            _ptp_master->start();
        }
        else {
            _ptp_slave  = new PTPSlave<Protocol<NIC_Ext, NIC_Int>>(this);
            _ptp_slave->start();
        }
    }

    // Chamado pela NIC quando chega frame com EtherType 0x88B5.
    // A NIC já garantiu que o frame é para esta máquina.
    void update(Ethernet::Protocol etype, Buffer_t * buf) override {
        if (!buf || buf->empty()) return;

        const Ethernet::Frame & f = buf->data();
        const ProtocolHeader * hdr = reinterpret_cast<const ProtocolHeader *>(buf->data().payload());

        // PTP interception
        if (hdr->dst_port == PTP_PORT) {
            if (_is_master && _ptp_master) {
                _ptp_master->handle_frame(buf);
            }
            else if (!_is_master && _ptp_slave) {
                _ptp_slave->handle_frame(buf);
            }
            else {
                this->free(buf);
            }
            return;
        }

        bool from_shm = _sender_is_internal(buf);

        // Distinção entre mensagens locais e mensagens copiadas do socket para o SHM:
        //   - MAC local (SHM) tem bytes[0] = 0x02  → gerada pela aplicação desta VM
        //   - MAC socket externo tem bytes[0] = 0x00 → copiada do socket pelo gateway
        // Somente mensagens locais devem ser reenviadas ao socket (evita loop
        // socket→SHM→socket→SHM→...).
        bool locally_originated = from_shm && (f.src().bytes[0] == 0x02);

        // Entrega ao Communicator local:
        //   - Sempre se veio do socket (entrega direta).
        //   - Somente se for mensagem local se veio do SHM (evita entrega duplicada:
        //     o frame que chegou do socket já foi entregue no path do socket).
        if (!from_shm || locally_originated) {
            if (f.dst() == Address::BROADCAST()) {
                Concurrent_Observed<Buffer_t, Port>::notifyAll(buf);
            } else {
                Concurrent_Observed<Buffer_t, Port>::notify(hdr->dst_port, buf);
            }
        }

        if (_nic_ext) {
            if (from_shm) {
                // SHM → Socket: somente para mensagens geradas localmente.
                // Mensagens copiadas do socket (bytes[0]=0x00) NÃO são reenviadas
                // ao socket — isso quebraria o loop de rebroadcast.
                if (locally_originated && (f.dst() == Address::BROADCAST() || !_is_local(f.dst()))) {
                    Address dst_phs_mac = (f.dst() == Address::BROADCAST())
                        ? Address::BROADCAST()
                        : Address{0, 0, 0, 0, f.dst().bytes[4], 0};
                    // Usa _ext_hw_mac (bytes[0]=0x00) como src no frame de socket,
                    // para que outros VMs possam identificar a origem corretamente.
                    auto * ext_buf = _nic_ext->alloc(dst_phs_mac, _ext_hw_mac, etype, f.size());
                    if (ext_buf) {
                        std::memcpy(ext_buf->data().payload(), f.payload(), f.size());
                        _nic_ext->send(ext_buf);
                    }
                }
            } else {
                // Socket → SHM: encaminha ao SHM para componentes locais receberem.
                // O src original (bytes[0]=0x00) é preservado para que o SHM rx
                // saiba que NÃO deve reenviar ao socket.
                if (f.dst() == Address::BROADCAST() || _is_local(f.dst())) {
                    Address dst_virt_mac = (f.dst() == Address::BROADCAST())
                        ? Address::BROADCAST()
                        : Address{0x02, 0, 0, 0, f.dst().bytes[4], (uint8_t)(hdr->dst_port % 256)};
                    auto * int_buf = _nic_int->alloc(dst_virt_mac, f.src(), etype, f.size());
                    if (int_buf) {
                        std::memcpy(int_buf->data().payload(), f.payload(), f.size());
                        _nic_int->send(int_buf);
                    }
                }
            }
        }
    }

    bool _sender_is_internal(Buffer_t * buf) {
        return _nic_int && _nic_int->is_mine(buf);
    }

    NIC_Ext * _nic_ext;
    NIC_Int * _nic_int;
    Address   _ext_hw_mac {};   // MAC físico do socket (bytes[0]=0x00)

    bool _is_master = false;

    PTPMaster<Protocol<NIC_Ext, NIC_Int>> * _ptp_master = nullptr;
    PTPSlave<Protocol<NIC_Ext, NIC_Int>> * _ptp_slave = nullptr;
};