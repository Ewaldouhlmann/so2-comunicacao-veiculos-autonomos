# SO2 — Sistema de Comunicação para Veículos Autônomos

**Disciplina:** INE5424 — Sistemas Operacionais II · UFSC 2026/1  
**Grupo A6:** Ewaldo Uhlmann Junior (22200358) · Gustavo Correa da Cunha (19203743) · Santiago Maszong (946630)

---

## O que é

Sistema distribuído de comunicação entre veículos autônomos e unidades de controle viário (RSU), executando em até 24 máquinas virtuais RISC-V sob QEMU. Implementa uma pilha de rede em camadas sobre **Ethernet raw sockets** (`AF_PACKET`, EtherType `0x88B5`), sincronização temporal via **PTP (IEEE 1588)**, sincronização espacial via **módulo de kernel Linux** e comunicação publish-subscribe via **Interest/Response (IEEE 1451 TEDS)**.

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
| `latency` | RSUs respondem LOC broadcasts com RSP unicast; veículos medem latência round-trip |
| `pubsub` | RSUs: PRODUCER de POSITION/QUADRANT + CONSUMER de VELOCITY. Veículos: PRODUCER de VELOCITY + CONSUMER de POSITION/QUADRANT |
| `full` | fase latency seguida de fase pubsub |
| `ptp` | só fase de sincronização PTP (60s) |

### SmartData — sistema publish-subscribe (P5)

`SmartData` abstrai o modelo Interest/Response sobre o `Communicator` existente. Cada instância assume um papel:

- **PRODUCER**: escuta `InterestMsg` do seu tipo, rastreia consumers por MAC, deduplica re-envios do mesmo consumer, dispara uma única `_response_thread` que envia `ResponseMsg` no menor período pedido. TTL automático de `3 × período` remove consumers inativos.
- **CONSUMER**: envia `InterestMsg` ao subscrever, re-envia a cada `2 × período` (renovação de TTL), coleta `ResponseMsg` via `get()`.

**Bus compartilhado:** todos os `SmartData` de uma VM compartilham um único thread de recepção que despacha cada pacote ao handler correto pelo campo `TEDSType`. Isso evita que múltiplos threads compitam pelo mesmo socket e percam pacotes de tipos diferentes.

---

## Comandos

```bash
make              # build x86 + RISC-V + kernel + test-all
make test-all     # roda T1 + T2 + T3 + T4 em sequência
make test-T1      # Cobertura máxima: 24 VMs × 10 msgs (latency)
make test-T2      # Stress de throughput: 6 VMs × 200 msgs (latency)
make test-T3      # PubSub em escala: 24 VMs × 40 msgs (pubsub)
make test-T4      # Validação de papéis P5: 8 VMs × 20 msgs (pubsub)
make test-T5      # Deduplicação de Interest: 5 VMs × 20 msgs (pubsub)
make test-T6      # Filtro de quadrante + PubSub: 8 VMs × 20 msgs (pubsub)
make build        # só compilação x86
make build-riscv  # só compilação RISC-V estático
make kernel       # só módulo de kernel
make kill         # encerra todas as VMs QEMU
make clean        # remove binários gerados (preserva Image e initramfs.cpio)
make analyze LOGS=logs/T4 NAME=T4_rerun   # reanálise de logs existentes sem rodar VMs
```

**Parâmetros sobrescrevíveis sem editar o Makefile:**

```bash
make test-T1 T1_VMS=12 T1_DURATION=30
make test-T2 T2_MSGS=100
make test-T4 T4_DURATION=45
```

> **Nota:** T5 e T6 são testes focados e não fazem parte do `test-all`. Execute-os separadamente para não acumular carga com os 24 VMs do T3.

---

## Suite de Testes

A suite cobre dois modos de operação independentes:

- **Latency (T1, T2):** valida a pilha P4 — broadcast LOC + RSP unicast + medição de latência.
- **PubSub (T3–T6):** valida a pilha P5 — Interest/Response via `SmartData`, filtro de quadrante da NIC e deduplicação.

Ao final de cada teste, `scripts/analyze_logs.sh` gera um relatório em `results/` e registra uma linha em `results/summary.csv`.

---

### T1 — Cobertura Máxima

```bash
make test-T1
```

**Configuração:** 24 VMs · 10 mensagens · modo `latency` · 90s

**Objetivo:** verificar que as 4 RSUs conseguem atender todos os 20 veículos simultaneamente sem perder mensagens. É o cenário mais próximo do deployment real — alta concorrência, baixo volume por VM.

**O que acontece:** cada veículo (VM5–VM24) envia 10 broadcasts LOC em intervalos de 500ms. As RSUs (VM1–VM4) respondem com RSP unicast. Os veículos medem a latência round-trip de cada resposta.

**Critério de sucesso:** ≥ 18/20 veículos recebem ao menos 1 RSP durante o período.

**Como interpretar o relatório:**

```
VM     KernelMod  QuadTest     SyncMsgs   Lat_med(us)
------------------------------------------------------------
VM5    YES        4/4          6          7080800us
VM22   YES        4/4          0          ---           ← não recebeu RSP
```

- `KernelMod YES` — `/proc/so2_location` disponível; posição correta
- `QuadTest 4/4` — `quadrant_of()` correto nos 4 sentidos
- `SyncMsgs` — número de RSP recebidos pelas VMs veículo
- `Lat_med` — latência média em µs; `---` se o QEMU foi encerrado antes de `stats.print()` executar

```
SUMÁRIO:
  VMs com sync      : 20/24
  Total msgs LOC    : 190
  Total RSP recv    : 75
  Latência média    : 7800000 us
  Latência min/max  : 5400000/12300000 us
```

O SUMÁRIO indica `[PASS]` quando pelo menos 1 VM recebeu sync e todos os módulos carregaram.

---

### T2 — Stress de Throughput

```bash
make test-T2
```

**Configuração:** 6 VMs · 200 mensagens · modo `latency` · 160s

**Objetivo:** validar que a latência se mantém estável sob alta taxa de mensagens contínuas. Com 200 msgs × 500ms = 100s de transmissão ininterrupta, detecta degradação de desempenho ao longo do tempo, vazamentos de buffer e contenção de semáforo.

> **Por que 160s?** O mínimo necessário é `boot(~12s) + envio(100s) + espera pós-envio(15s) = 127s`. Os 160s dão margem de 33s para que `stats.print()` execute antes do `killall`.

**O que acontece:** 2 RSUs (VM1, VM2) e 2 veículos (VM5, VM6) trocam mensagens LOC/RSP por 100s. As VMs 3, 4 ficam como RSUs adicionais passivas.

**Critério de sucesso:** latência média < 50ms (50.000µs) para VM5 e VM6.

**Como interpretar o relatório:**

```
VM     KernelMod  QuadTest     SyncMsgs   Lat_med(us)
------------------------------------------------------------
VM5    YES        4/4          142        45230us
VM6    YES        4/4          142        48100us
```

```
SUMÁRIO:
  VMs com sync      : 2/6
  Total msgs LOC    : 288
  Total RSP recv    : 284
  Latência média    : 46665 us
  Latência min/max  : 3200/98000 us
```

- `SyncMsgs ~142` de 200 enviados é normal — o tempo total inclui boot (~12s) e finalização
- Se `Lat_med` aparecer acima de 50.000us (50ms), há problemas de bloqueio no `Communicator`
- SUMÁRIO sem `Lat_med` indica que o QEMU foi encerrado antes de `stats.print()` — aumente `T2_DURATION`

---

### T3 — PubSub em Escala

```bash
make test-T3
```

**Configuração:** 24 VMs · 40 mensagens · modo `pubsub` · 60s

**Objetivo:** validar o P5 em escala máxima — todos os 20 veículos enviam `InterestMsg` e recebem `ResponseMsg` de POSITION e QUADRANT das RSUs via modelo time-triggered (IEEE 1451 TEDS).

**O que acontece:**
- RSUs (VM1–VM4) instanciam `SmartData` PRODUCER de POSITION e QUADRANT, e CONSUMER de VELOCITY
- Veículos (VM5–VM24) instanciam `SmartData` PRODUCER de VELOCITY e CONSUMER de POSITION/QUADRANT
- Cada veículo envia Interests e coleta respostas periódicas
- O filtro de quadrante da NIC garante que cada veículo só se comunica com a RSU do seu quadrante

**Critério de sucesso:** ≥ 15/20 veículos recebem POSITION e ≥ 10/20 recebem QUADRANT.

**Como interpretar o relatório:**

```
VM     KernelMod  QuadTest     SyncMsgs   PubSub
------------------------------------------------------------
VM1    YES        4/4          15         ---       ← RSU: SyncMsgs = responses PubSub enviadas
VM8    YES        4/4          9          P5/Q4     ← veículo: P=POSITION recebidas, Q=QUADRANT
VM5    YES        4/4          0          ---       ← veículo sem comunicação (quad sem RSU ativa?)
```

```
SUMÁRIO:
  VMs com pubsub    : 18/24
  Total Interests   : 273
  Total Responses   : 202
```

O **P5 PubSub Summary** mostra métricas de toda a execução:

```
P5 PubSub Summary — T3_pubsub_escala
================================================================
  VMs with active PRODUCER:   24/24   ← todos instanciaram SmartData PRODUCER
  VMs with active CONSUMER:   24/24   ← todos instanciaram SmartData CONSUMER
  VMs that sent VELOCITY:     20/24   ← veículos que responderam a Interests de VELOCITY
  VMs that received POSITION: 20/24   ← veículos que receberam respostas de POSITION
  Interest deduplication:     113 events  ← re-envios de Interest deduplicados pelo PRODUCER
  Interest cancellation:      0 events    ← Cancels chegados (0 = VMs encerradas abruptamente)
================================================================
```

> Se o T3 falhar com KernelMod=NO em todas as VMs, o sistema host estava sobrecarregado. Execute `make test-T3` isolado após aguardar os outros processos terminarem.

---

### T4 — PubSub Role Validation

```bash
make test-T4
```

**Configuração:** 8 VMs · 20 mensagens · modo `pubsub` · 30s

**Objetivo:** verificar que os papéis P5 estão corretamente atribuídos e que o fluxo end-to-end funciona:
- VM1–VM4 (RSUs): PRODUCER de POSITION/QUADRANT + CONSUMER de VELOCITY
- VM5–VM8 (veículos, todos em quad=11): PRODUCER de VELOCITY + CONSUMER de POSITION/QUADRANT

**O que acontece:**
- VM1 (quad=11) envia Interest de VELOCITY; VM5–VM8 recebem e começam a enviar velocidade
- VM5–VM8 enviam Interest de POSITION/QUADRANT; VM1 recebe e começa a enviar posição/quadrante
- VM2–VM4 não recebem nada (veículos estão em quad=11, RSUs 2–4 são quad=01/10/00 — filtradas pela NIC)

**Critério de sucesso:**

```
T4 Pass Criteria:
[PASS] VMs that sent VELOCITY: 4/4    ← 4 veículos enviaram VELOCITY (um por RSU que pediu)
[PASS] VMs that received POSITION: 4/4 ← 4 veículos receberam POSITION da RSU do seu quad
[PASS] T4 all criteria met
```

**Como interpretar o relatório:**

```
VM     KernelMod  QuadTest     SyncMsgs   PubSub
------------------------------------------------------------
VM1    YES        4/4          19         ---       ← RSU quad=11: responses enviadas
VM2    YES        4/4          0          ---       ← RSU quad=01: sem veículos → silêncio correto
VM5    YES        4/4          16         P10/Q6   ← veículo: 10 POSITION + 6 QUADRANT de VM1
```

- `VM2–VM4 SyncMsgs=0` é **esperado** — o filtro de quadrante está funcionando
- `Interest deduplication: 35 events` — os re-envíos de Interest (period×2) estão sendo deduplicados sem criar threads extras no PRODUCER
- `Interest cancellation: 8 events` — 4 veículos × 2 tipos (POSITION + QUADRANT) = 8 Cancels ao encerrar

---

### T5 — Interest Deduplication

```bash
make test-T5
```

**Configuração:** 5 VMs · 20 mensagens · modo `pubsub` · 25s

**Objetivo:** verificar que Interests repetidos do mesmo consumer não acumulam threads de resposta no PRODUCER. O cenário isola o par VM1 (RSU quad=11) e VM5 (veículo quad=11) — únicos no mesmo quadrante.

**O que acontece:**
- VM1 envia Interest de VELOCITY a VM5; VM5 loga `Interest NOVO` e inicia **uma** thread de resposta
- O mecanismo de re-envio (`_resend_loop`) re-envia o Interest a cada `period × 2` = 4s
- VM5 loga `Interest deduplicated` em cada re-envio — reconhece o mesmo consumer sem criar nova thread
- VM2–VM4 (outros quads) não chegam a VM5 — filtradas pela NIC

**Critério de sucesso:**

```
T5 Deduplication Criteria:
[PASS] Interest deduplication: 9 events   ← dedup funcionou (re-envios detectados)
[PASS] At least 1 VM sent VELOCITY        ← VM5 respondeu ao Interest de VM1
[PASS] At least 1 VM received POSITION    ← VM5 recebeu POSITION de VM1
```

**Como interpretar o relatório:**

```
VM     KernelMod  QuadTest     SyncMsgs   PubSub
------------------------------------------------------------
VM1    YES        4/4          16         ---       ← RSU quad=11: recebeu VELOCITY de VM5
VM5    YES        4/4          16         P10/Q6   ← veículo quad=11: POSITION/QUADRANT de VM1
VM2    YES        4/4          0          ---       ← RSU quad=01: sem atividade (correto)
```

- `Interest deduplication ≥ 1` é o indicador principal — confirma que o PRODUCER reconhece re-envios
- `VMs that sent VELOCITY: 1/5` — apenas VM5 é esperado (único veículo em quad=11)
- A linha `[FAIL] VMs that sent VELOCITY: 1/4` **não aparece mais** — o critério de cobertura de T4 não se aplica ao cenário de T5

> Para verificar que nenhuma thread extra foi criada em VM5, execute:
> ```bash
> grep -a "iniciando respostas periodicas" logs/T5/vm5.log | wc -l
> # deve retornar 1
> ```

---

### T6 — Quadrant Filter + PubSub

```bash
make test-T6
```

**Configuração:** 8 VMs · 20 mensagens · modo `pubsub` · 35s

**Objetivo:** verificar que o filtro de quadrante da NIC bloqueia corretamente mensagens entre VMs em quadrantes diferentes, enquanto permite comunicação no mesmo quadrante.

**Cenário:**
- VM1 RSU quad=11 | VM2 RSU quad=01 | VM3 RSU quad=10 | VM4 RSU quad=00
- VM5–VM8: veículos **todos em quad=11**

**Esperado:**
- VM1 recebe VELOCITY de VM5–VM8 (mesmo quad=11) ✓
- VM2–VM4 **não recebem** VELOCITY (veículos são quad=11, Interests de VM2–4 são filtrados pela NIC de VM5–VM8) ✓
- VM5–VM8 recebem POSITION apenas de VM1 (único RSU em quad=11) ✓
- Logs de VM2–VM4 mostram `DESCARTADO` para todos os pacotes de quad=11 ✓

**Critério de sucesso:**

```
T4 Pass Criteria:
[PASS] VMs that sent VELOCITY: 4/4    ← 4 veículos serviram ao único RSU acessível (VM1)
[PASS] VMs that received POSITION: 4/4 ← 4 veículos receberam de VM1
[PASS] T4 all criteria met
```

**Como interpretar o relatório:**

```
VM     KernelMod  QuadTest     SyncMsgs   PubSub
------------------------------------------------------------
VM1    YES        4/4          14         ---       ← RSU quad=11: recebeu VELOCITY de VM5-8
VM2    YES        4/4          0          ---       ← RSU quad=01: 0 msgs — filtro ativo ✓
VM5    YES        4/4          15         P9/Q6    ← veículo: só recebe de VM1
```

Para confirmar que o filtro atuou ativamente (e não apenas que os pacotes se perderam):

```bash
grep -ac "DESCARTADO" logs/T6/vm2.log   # deve ser >> 0
```

---

## Interpretando o relatório completo

### Tabela por VM

A tabela adapta suas colunas ao modo do teste:

**Testes latency (T1, T2):**

| Coluna | Significado |
|--------|-------------|
| `KernelMod` | `YES` = `/proc/so2_location` disponível e posição lida com sucesso |
| `QuadTest` | `4/4` = `quadrant_of()` correto nos 4 sentidos (NE, NW, SE, SW) |
| `SyncMsgs` | Número de RSP unicast recebidos pelo veículo |
| `Lat_med(us)` | Latência round-trip média em µs. `---` = `stats.print()` não executou antes do `killall` |

**Testes pubsub (T3–T6):**

| Coluna | Significado |
|--------|-------------|
| `KernelMod` | `YES` = `/proc/so2_location` disponível e posição lida com sucesso |
| `QuadTest` | `4/4` = `quadrant_of()` correto nos 4 sentidos (NE, NW, SE, SW) |
| `SyncMsgs` | Número de responses PubSub contabilizadas (POSITION + QUADRANT recebidos) |
| `PubSub` | `P<n>/Q<n>` = n POSITION + n QUADRANT recebidos via SmartData. `---` em RSUs (só produzem) |

### SUMÁRIO

Consolidado de todos os VMs. Os campos variam por modo:

**T1/T2 (latency):** `Total msgs LOC` · `Total RSP recv` · `Latência média` · `Latência min/max`

**T3–T6 (pubsub):** `VMs com pubsub` · `Total Interests` · `Total Responses`

O `VEREDICTO` indica:
- `[PASS]` quando todos os critérios do teste foram atendidos
- `[FAIL]` com descrição do que falhou (ex: VMs sem módulo, nenhuma mensagem recebida)
- `[WARN]` para situações esperadas mas não ideais (ex: QuadrantTest < 4/4)

### P5 PubSub Summary (testes T3–T6)

Aparece apenas nos testes em modo pubsub. Mostra métricas de SmartData agregadas:

| Campo | Significado |
|-------|-------------|
| `VMs with active PRODUCER` | VMs que chamaram `SmartData::start()` (PRODUCER registered) |
| `VMs with active CONSUMER` | VMs que chamaram `SmartData::subscribe()` (CONSUMER registered) |
| `VMs that sent VELOCITY` | VMs que produziram pelo menos 1 VELOCITY response |
| `VMs that received POSITION` | VMs que receberam pelo menos 1 POSITION response |
| `Interest deduplication` | Total de re-envios de Interest deduplicados (TTL renovado sem thread extra) |
| `Interest cancellation` | Total de Cancels recebidos pelos PRODUCERs ao encerramento |

O bloco de critérios varia por teste:
- **T4 / T6:** `T4 Pass Criteria` — verifica cobertura total (todos os veículos serviram todos os RSUs do seu quad)
- **T5:** `T5 Deduplication Criteria` — verifica que a deduplicação ocorreu pelo menos uma vez

### CSV acumulativo

`results/summary.csv` acumula uma linha por execução:

```
timestamp,test_name,total_vms,kernel_ok,quad_ok,vms_sync,vms_pubsub,msgs_sent,rsp_recv,lat_avg_us,lat_min_us,lat_max_us
```

Permite comparar resultados entre rodadas e acompanhar regressões ao longo do desenvolvimento.

---

## Estrutura do projeto

```
├── Makefile
├── app/
│   ├── main.cpp          wiring principal; despacha para RCU ou LocationSensor por vm_id
│   ├── vehicle.h         tipos Vehicle, Component e aliases da pilha
│   ├── spatial.h         Origin, Quadrant (00/01/10/11), LocationManager, PositionTracker
│   ├── rcu.h             RSU: run() latency + run_pubsub() PRODUCER de POS/QUAD + CONSUMER de VEL
│   ├── sensor.h          Veículo: run() latency + run_pubsub() PRODUCER de VEL + CONSUMER de POS/QUAD
│   ├── pubsub.h          TEDSType, InterestMsg (12B), ResponseMsg (20B), CancelMsg, helpers
│   └── smart_data.h      SmartData PRODUCER/CONSUMER com bus compartilhado e re-envio automático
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
│   ├── build_kernel_module.sh  compila o .ko para RISC-V
│   ├── pack.sh                 empacota app_riscv + .ko no initramfs customizado
│   └── analyze_logs.sh         analisa logs, gera relatório por teste + CSV acumulativo
├── test/
│   ├── communication/    CSVs de configuração de testes
│   └── test_*.cpp        testes unitários (posição, timestamp, NIC, engine)
└── results/              relatórios gerados (ignorado pelo git)
```

---

## Fluxo de mensagens PubSub (modo `pubsub`)

```
Veículo (VM5)                          RSU (VM1, quad=11)
─────────────────────────────────────────────────────────
subscribe(POSITION, 1s)
  → InterestMsg{POSITION, 1s} ──────────────────────────► PRODUCER recebe
                                                            Interest NOVO de VM5
                                                            inicia _response_thread
                               ◄── ResponseMsg{POSITION} ── envia a cada 1s
[PubSub VM5] POSITION recebida ◄──────────────────────────

_resend_loop (t=2s):
  → InterestMsg{POSITION, 1s} ──────────────────────────► Interest deduplicated
                                                            (renova TTL, sem nova thread)

subscribe(VELOCITY, 2s)  ←── vm1 envia Interest
  PRODUCER de VELOCITY recebe
  Interest NOVO de VM1
  inicia _response_thread
  ResponseMsg{VELOCITY} ────────────────────────────────► VM1 recebe VELOCITY

stop() → CancelMsg{POSITION} ─────────────────────────► Interest cancelled
                                                            (consumer removido)
```
