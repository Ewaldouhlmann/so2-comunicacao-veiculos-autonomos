# SO2 — Sistema de Comunicação para Veículos Autônomos

**Disciplina:** INE5424 — Sistemas Operacionais II · UFSC 2026/1  
**Grupo A6:** Ewaldo Uhlmann Junior (22200358) · Gustavo Correa da Cunha (19203743) · Santiago Maszong (946630)

---

## O que é

Sistema distribuído de comunicação entre veículos autônomos e unidades de controle viário (RSU), executando em 24 máquinas virtuais RISC-V sob QEMU. Implementa uma pilha de rede em camadas sobre **Ethernet raw sockets** (`AF_PACKET`, EtherType `0x88B5`), sincronização temporal via **PTP (IEEE 1588)**, sincronização espacial via **módulo de kernel Linux** e comunicação publish-subscribe via **Interest/Response (IEEE 1451 TEDS)**.

---

## Arquitetura

```
Aplicação (RCU / LocationSensor)
    └── SmartData / Component
            └── Communicator<Protocol>     porta lógica; receive bloqueante
                    └── Protocol<NIC_Socket, NIC_Shm>
                            ├── NIC_Socket<Engine_Socket>   rede externa (AF_PACKET)
                            └── NIC_Shm<Engine_Shm>         memória compartilhada intra-VM
```

### VMs e papéis

| VMs | Papel | Posição |
|-----|-------|---------|
| 1 | RSU — quadrante **11** (x≥0, y≥0) | (500, 500) |
| 2 | RSU — quadrante **01** (x<0, y≥0) | (−500, 500) |
| 3 | RSU — quadrante **10** (x≥0, y<0) | (500, −500) |
| 4 | RSU — quadrante **00** (x<0, y<0) | (−500, −500) |
| 5–24 | Veículos | posição inicial variada; movimento aleatório ±10m/500ms |

### Módulo de kernel (`so2_location.c`)

O módulo `so2_location.ko` expõe `/proc/so2_location` com a posição atual da VM:

```
x=<N> y=<N>
```

- RSUs: posição fixa nos cantos ±500
- Veículos: delta aleatório `[-10, +10]` a cada 500ms via `get_random_u32()` + `timer_list`
- Parâmetro de carga: `insmod so2_location.ko vm_id=<N>`

### Sistema de quadrantes

Quadrante de B em relação a A é determinado pelo sinal de `(B.x − A.x, B.y − A.y)`:

| dx | dy | Quadrante |
|----|----|-----------|
| ≥0 | ≥0 | **11** |
| <0 | ≥0 | **01** |
| ≥0 | <0 | **10** |
| <0 | <0 | **00** |

### Modos de operação

| Modo | Descrição |
|------|-----------|
| `latency` | RSUs respondem LOC broadcasts com RSP unicast; veículos medem latência |
| `pubsub` | RSUs como PRODUCER (POSITION, QUADRANT); veículos como CONSUMER (Interest/Response) |
| `full` | latency seguido de pubsub |
| `ptp` | só fase de sincronização PTP (60s) |

---

## Comandos

```bash
make              # build x86 + RISC-V + kernel + test-all
make test-all     # roda T1 + T2 + T3 em sequência
make test-T1      # Cobertura máxima: 24 VMs × 10 msgs
make test-T2      # Stress de throughput: 6 VMs × 200 msgs
make test-T3      # PubSub em escala: 24 VMs × 40 msgs (P5)
make build        # só compilação x86
make build-riscv  # só compilação RISC-V estático
make kernel       # só módulo de kernel
make kill         # encerra todas as VMs QEMU
make clean        # remove binários gerados (preserva Image e initramfs.cpio)
```

**Parâmetros sobrescrevíveis sem editar o Makefile:**

```bash
make test-T1 T1_VMS=12 T1_DURATION=30
make test-T2 T2_MSGS=100
make analyze LOGS=logs/T1 NAME=T1_rerun   # reanálise sem rodar VMs
```

---

## Suite de Testes

A suite é composta por três cenários com objetivos e critérios de sucesso distintos. Ao final de cada teste, `scripts/analyze_logs.sh` gera um relatório em `results/` e registra uma linha em `results/summary.csv` para acompanhamento histórico.

### T1 — Cobertura Máxima

```
make test-T1
```

**Configuração:** 24 VMs · 10 mensagens · modo `latency` · 45s

**Objetivo:** verificar que as 4 RSUs conseguem atender todos os 20 veículos simultaneamente sem perder mensagens. É o cenário mais próximo do deployment real — alta concorrência, baixo volume por VM.

**Critério de sucesso:** ≥ 18/20 veículos recebem ao menos 1 RSP durante o período.

**O que valida:**
- Módulo kernel carregado em todas as 24 VMs (`/proc/so2_location` disponível)
- QuadrantTest 4/4 em todas as VMs
- RSUs ativas e responsivas sob carga paralela

---

### T2 — Stress de Throughput

```
make test-T2
```

**Configuração:** 6 VMs · 200 mensagens · modo `latency` · 120s

**Objetivo:** validar que a latência se mantém estável sob alta taxa de mensagens contínuas. Com 200 mensagens × 500ms = 100s de transmissão ininterrupta, detecta degradação de desempenho ao longo do tempo, vazamentos de buffer e colisões de semáforo.

**Critério de sucesso:** latência média < 50ms para cada veículo (VMs 5 e 6).

**O que valida:**
- Estabilidade da latência ao longo do tempo (sem crescimento progressivo)
- Ausência de perda de mensagens sob alta taxa
- Integridade do semáforo do Communicator sob carga prolongada

---

### T3 — PubSub em Escala

```
make test-T3
```

**Configuração:** 24 VMs · 40 mensagens · modo `pubsub` · 60s

**Objetivo:** validar o P5 completo — todos os veículos enviam `InterestMsg` e recebem `ResponseMsg` de `POSITION` e `QUADRANT` das RSUs via modelo time-triggered (IEEE 1451 TEDS).

**Critério de sucesso:** ≥ 15/20 veículos recebem POSITION e ≥ 10/20 recebem QUADRANT.

**O que valida:**
- `SmartData` PRODUCER nas RSUs: dispara thread periódica ao receber Interest
- `SmartData` CONSUMER nos veículos: envia Interest, coleta Responses via `get()`
- Distinção correta entre `InterestMsg` (12 bytes) e `ResponseMsg` (20 bytes) pelo tamanho do payload
- Serialização/deserialização de `TEDSType::POSITION` e `TEDSType::QUADRANT`
- Escalonamento por `vm_id` evitando inundação simultânea da rede

---

### Relatório unificado

Após cada teste, `scripts/analyze_logs.sh` imprime na tela e salva em `results/`:

```
================================================================
  SO2 INE5424 — Grupo A6 — Relatório de Teste
================================================================
  Teste      : T1_cobertura_maxima
  Data/Hora  : 2026-06-08_14:23:01
================================================================

VM     KernelMod  QuadTest     SyncMsgs   Lat_med(us)  PubSub
----------------------------------------------------------------------
VM1    YES        4/4          8          ---          ---
VM2    YES        4/4          6          ---          ---
...
VM5    YES        4/4          9          12430us      ---
...

================================================================
  SUMÁRIO — T1_cobertura_maxima
================================================================
  VMs executadas    : 24
  Módulo kernel OK  : 24/24
  QuadrantTest 4/4  : 24/24
  VMs com sync      : 20/24
  Total msgs LOC    : 180
  Total RSP/POSITION: 156
  Latência média    : 11800 us
  Latência min/max  : 3200/48900 us

  VEREDICTO: [PASS] Todos os critérios atendidos
================================================================
```

O arquivo `results/summary.csv` acumula uma linha por execução com timestamp, permitindo comparar resultados entre rodadas.

---

## Estrutura do projeto

```
├── Makefile
├── app/
│   ├── main.cpp          wiring principal; despacha para RCU ou LocationSensor
│   ├── vehicle.h         tipos Vehicle, Component e aliases da pilha
│   ├── spatial.h         Origin, Quadrant (00/01/10/11), LocationManager, PositionTracker
│   ├── rcu.h             RSU: run() latency + run_pubsub() PRODUCER
│   ├── sensor.h          Veículo: run() latency + run_pubsub() CONSUMER
│   ├── pubsub.h          TEDSType, InterestMsg (12B), ResponseMsg (20B), helpers
│   └── smart_data.h      SmartData PRODUCER/CONSUMER com thread periódica
├── lib/
│   ├── core/             buffer.h, list.h, observer.h, so2_semaphore.h, traits.h
│   ├── network/          ethernet, NIC, Engine_Socket, Engine_Shm, NIC_Shm, NIC_Socket
│   ├── protocol/         Protocol, Communicator, Message
│   └── time/             ClockManager, PTP master/slave, ptp_defs
├── src/                  implementações .cpp
├── kernel/
│   ├── so2_location.c    módulo Linux: /proc/so2_location, timer_list, spinlock
│   └── Makefile
├── scripts/
│   ├── build_kernel_module.sh  compila o .ko para RISC-V (segue tutorial LISHA)
│   ├── pack.sh                 empacota app_riscv + .ko no initramfs
│   └── analyze_logs.sh         analisa logs de VMs e gera relatório + CSV
├── test/
│   ├── communication/    CSVs de configuração de testes
│   └── test_*.cpp        testes unitários (posição, timestamp, NIC, engine)
└── results/              relatórios gerados (ignorado pelo git)
```