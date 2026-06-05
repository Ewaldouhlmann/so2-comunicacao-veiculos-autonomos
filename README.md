# SO2 — Projeto 1: Comunicação Ethernet com Raw Sockets

**Disciplina:** INE5424 — Sistemas Operacionais II · UFSC 2026/1  
**Grupo A6:** Ewaldo Uhlmann Junior (22200358) · Gustavo Correa da Cunha (19203743) · Santiago Maszong (946630)

---

## O que é

Implementação de comunicação entre instâncias via **Ethernet raw sockets** (`AF_PACKET`).
Suporta dois modos:

1. **Broadcast**: Mensagens para todas as instâncias na mesma interface (compatível com versões anteriores)
2. **Unicast**: Mensagens ponto-a-ponto para MAC específico (VM → VM)

A arquitetura segue o modelo em camadas da disciplina:

```
Aplicação (Component)
    └── Communicator<Protocol>   — porta lógica; blocking receive (semáforo)
            └── Protocol<NIC>    — cabeçalho (portas e TIMESTAMP); demultiplexação
                    └── NIC<Engine>  — buffers, estatísticas, observer por EtherType
                            └── Engine    — AF_PACKET raw socket (Linux)
                                  └── Kernel
```

### Fluxo de envio

**Broadcast:**
`App` → `Communicator::send()` → `Protocol::send(broadcast)` → `NIC::send()` → `Engine::sendto()`

**Unicast:**
`App` → `Communicator::send(dst_mac, dst_port)` → `Protocol::send(dst_mac)` → `NIC::send()` → `Engine::sendto()`

### Fluxo de recepção

`Engine::recv()` ← `NIC::receive_into()` ← `Protocol._receiver_thread` → `NIC::notify(EtherType)` → `Protocol::update()` → `Concurrent_Observed::notify(porta)` → `Communicator` (semáforo v()) → `Component`


## Comandos disponíveis

| Comando | O que faz |
|---------|-----------|
| `make` | Compila tudo (x86 + RISC-V), empacota e roda teste automático PTP + Latency|
| `make build` | Compila versão x86 (`app`) |
| `make build-riscv` | Compila versão RISC-V estática (`app_riscv`) |
| `make test-ptp` | Executa o teste PTP com múltiplas VMs no QEMU |
| `make test-latency` | Executa o teste de latência com múltiplas VMs no QEMU |
| `make test-unit` | Executa todos os testes unitários (timestamp, position, spatial) |
| `make test-timestamp` | Executa teste unitário de unicidade de timestamp (PTP local) |
| `make test-position` | Executa teste de posição relativa e LocationManager |
| `make test-spatial` | Executa teste de quadrantes e cálculo de distância (M8) |
| `make kill` | Encerra todas as VMs QEMU |
| `make stop` | Encerra VMs + sessão tmux |
| `make clean` | Remove binários, logs e arquivos temporários |

Parâmetros opcionais:
- `NUM_VMS` (default: 5) → quantidade de VMs
- `NUM_MSGS` (default: 100) → número de mensagens enviadas

Exemplo:
```bash
make NUM_VMS=3 NUM_MSGS=50
```

---

## Configuração de Testes via CSV

A aplicação `app` pode ser configurada via arquivo CSV para definir qual VM envia/recebe mensagens e para qual destino.

### Uso

```bash
./app [interface] [csv_file]
```

Exemplos:
```bash
./app eth0 test/communication/tests.csv           # Explícito
./app eth0                                         # Usa padrão (test/communication/tests.csv)
./app                                              # Usa eth0 e teste padrão
```

### Formato CSV

Arquivo localizado em `test/communication/tests.csv` com as colunas:

```csv
vm_id,component_name,port,num_messages,dst_vm,dst_port,msg_count,delay_ms
```

| Campo | Tipo | Descrição |
|-------|------|-----------|
| `vm_id` | int | ID da VM (1-5) |
| `component_name` | string | Nome do componente (`sensor`, `ecu`, `powertrain`, etc) |
| `port` | int | Porta do componente (5000+) |
| `num_messages` | int | Total de mensagens para o teste |
| `dst_vm` | int | VM destino para envio |
| `dst_port` | int | Porta destino |
| `msg_count` | int | Quantidade de mensagens a enviar (0 = apenas recebe) |
| `delay_ms` | int | Delay entre mensagens em ms |

### Exemplo

```csv
vm_id,component_name,port,num_messages,dst_vm,dst_port,msg_count,delay_ms
1,sensor,5001,100,2,5002,10,5
1,powertrain,5003,100,3,5002,0,0
2,ecu,5002,100,1,5001,0,0
3,gateway,5000,100,1,5001,0,0
```

**Interpretação:**
- **VM1 sensor**: Envia 10 mensagens para VM2 ECU, com 5ms de delay entre cada
- **VM1 powertrain**: Apenas recebe (msg_count=0)
- **VM2 ecu**: Apenas recebe
- **VM3 gateway**: Apenas recebe

### Arquivos de Teste Disponíveis

| Arquivo | Descrição |
|---------|-----------|
| `test/communication/tests.csv` | Teste padrão com 1 sender (VM1→VM2) |
| `test/communication/tests_simple.csv` | Teste simples: 10 mensagens VM1→VM2 |
| `test/communication/tests_multi_vm.csv` | Múltiplas VMs enviando simultaneamente |
| `test/communication/tests_stress.csv` | Teste de carga com alta frequência |

### Resultado dos Testes

Os resultados aparecem nos logs das VMs em `logs/`:

```
logs/vm1.log
logs/vm2.log
...
```

Cada log contém:
- Mensagens enviadas/recebidas
- Timestamps de envio/recebimento
- Latências calculadas (RTT / 2)
- Estatísticas finais (média, p50, p90, p99)

---

### 🧪 **Teste automático de latência**

```bash
make test-latency
```

O teste executa múltiplas VMs em paralelo usando QEMU e rede multicast virtual.
O comportamento da aplicação segue um padrão de benchmark distribuído:

- A **VM1 atua como nó emissor (sender)**  
- As demais VMs atuam como **receptoras (receivers)**

#### Fluxo do teste

1. A VM1 envia mensagens do tipo `PING` para **todas as outras VMs**
2. Cada VM receptora, ao receber um `PING`:
   - responde imediatamente com um `PONG`
   - preserva o timestamp original da mensagem
3. Ao receber o `PONG`, a VM1:
   - calcula o **RTT (Round-Trip Time)**
   - estima a latência como `RTT / 2`
   - armazena a amostra

#### Coleta de métricas

As amostras de latência são armazenadas e, ao final da execução, são calculadas para VM1 (Sender):

- média
- mínimo
- máximo
- percentis (p50, p90, p99)
---


#### Saída esperada:
=== Teste SO2 P1 — 5 VMs, 100 msgs ===

VM1 MAC=00:00:00:00:00:01
VM2 MAC=00:00:00:00:00:02
VM3 MAC=00:00:00:00:00:03
VM4 MAC=00:00:00:00:00:04
VM5 MAC=00:00:00:00:00:05
...

>>> Rodando testes (60s)...

=== Resultados ===

--- VM1 ---
=== Latencia de Comunicação - VM1 ===
média    : 2504 µs
mín      : 850 µs
máx      : 21434 µs
p50      : 2115 µs
p90      : 3651 µs
p99      : 21331 µs
==============================

--- VM2 ---

--- VM3 ---

--- VM4 ---

--- VM5 ---

✓ logs em logs/

---
Logs

Os logs completos de cada VM ficam em:

logs/vm1.log
logs/vm2.log
...

### 🧪 **Teste automático PTP**

```bash
make test-ptp
```

Este teste valida a precisão da sincronização de relógio entre as máquinas virtuais utilizando o protocolo PTP (Precision Time Protocol) simplificado. O objetivo é garantir que todas as VMs compartilhem a mesma noção de tempo, essencial para o cálculo preciso de latências em sistemas distribuídos.

- A **VM1 atua como master**  
- As demais VMs atuam como **slaves**

#### Fluxo do teste

1. Eleição de Master/Slave:
      -A VM1 é instanciada automaticamente como PTP Master. Ela serve como a referência de tempo (Grandmaster clock).
      -As VMs 2 a 5 são instanciadas como PTP Slaves.

2. Troca de Mensagens (Sync/Follow Up):
      -O Master envia periodicamente pacotes de sincronização com seu timestamp atual.
      -Os Slaves recebem esses pacotes e respondem com requisições de atraso para calcular o tempo de trânsito na rede (Path Delay).

3. Cálculo de Offset:
      -Cada Slave calcula a diferença entre seu relógio local e o relógio do Master.
      -O Slave ajusta seu relógio lógico via ClockManager para eliminar o desvio (drift)

#### Coleta de métricas

Ao final do teste, o comando _print-ptp filtra os logs para exibir a saúde da sincronização:
   -Sync Offset: O erro residual entre o Slave e o Master (medido em microsegundos).
   -Path Delay (MS/SM): O tempo que a mensagem leva para atravessar a rede virtual entre Master-Slave e Slave-Master.
   -Asimetría: Diferença entre os caminhos de ida e volta, usada para refinar o ajuste.
   -Ciclos de Sincronização: Quantidade de ajustes realizados durante o tempo de teste.
---


#### Saída esperada:

=========================================
  TEST PTP — 5 VMs
=========================================
>>> Correndo test PTP (60s)...

=== Resultados PTP ===

--- VM1 ---
[PTP] VM1 detected: Initializating PTPMaster...
[PTPMaster] Synchronization loop started (period=100 ms)
[PTPMaster] Thread started
[PTPMaster] ---- Sync cycle start ----
[PTPMaster] SYNC sent: t1=1778489818354873 us (result=43)
[PTPMaster] FOLLOW_UP sent: t1=1778489818354873 us (result=43)
[PTPMaster] DELAY_REQ received from 02:00:00:00:02:88: t3=1778489818536677 us, t4=1778489818558247 us
[PTPMaster] DELAY_REQ received from 02:00:00:00:02:88: t3=1778489818536677 us, t4=1778489818607641 us
[PTPMaster] DELAY_REQ received from 02:00:00:00:03:88: t3=1778489818551686 us, t4=1778489818655626 us
[PTPMaster] Received 3 DELAY_REQ messages
[PTPMaster] DELAY_RESP sent to 02:00:00:00:02:88: t1(t4)=1778489818558247 us, t3=1778489818536677 us (result=43)
[PTPMaster] DELAY_RESP sent to 02:00:00:00:02:88: t1(t4)=1778489818607641 us, t3=1778489818536677 us (result=43)
[PTPMaster] DELAY_RESP sent to 02:00:00:00:03:88: t1(t4)=1778489818655626 us, t3=1778489818551686 us (result=43)
...

--- VM2 ---
[PTP] VM2 detected: Instantiating PTPSlave...
[PTPSlave] Thread started
[PTPSlave] Synchronization loop started
[PTPSlave] ---- Sync cycle start ----
[PTPSlave] SYNC received: t1=1778489818354873 us, t2=1778489818358536 us
[PTPSlave] FOLLOW_UP received: precise t1=1778489818354873 us
[PTPSlave] DELAY_REQ sent: t3=1778489818536677 us (result=43)
[PTPSlave] DELAY_REQ sent: t3=1778489818536677 us
[PTPSlave] DELAY_RESP received: t4=1778489818558247 us, t3_echo=1778489818536677 us
[PTPSlave] Timestamps: t1=1778489818354873, t2=1778489818358536, t3=1778489818536677, t4=1778489818558247
[PTPSlave] d_ms=3663 us, d_sm=21570 us, clock_offset=8953 us
[PTPSlave] Cycle complete: offset applied = 8953 us
...
==============================

✓ logs em logs/

---
Logs

Os logs completos de cada VM ficam em:

logs/ptp_vm1.log
logs/ptp_vm2.log
...



## Estrutura do projeto

```
include/
  ethernet.h          — Frame, Address, Protocol, MTU
  engine.h            — interface Engine (AF_PACKET)
  nic.h               — NIC<Engine> template; buffers; estatísticas; observer
  protocol.h          — Protocol<NIC> template; header porta; receiver_thread
  communicator.h      — Communicator<Protocol> template; semáforo bloqueante
  message.h           — Message; serialização até MTU bytes
  vehicle.h           — Vehicle; VM com NIC, Protocol e componentes
  component.h         — Component; processo lógico que usa Communicator
  buffer.h            — Buffer<T> genérico com pool
  observer.h          — Conditional_Data_Observer / Concurrent_Observer
  list.h / traits.h / so2_semaphore.h — utilitários

src/
  engine.cpp          — implementação AF_PACKET (socket, bind, send, recv)
  ethernet.cpp        — inicialização do endereço estático
  message.cpp         — implementação de Message
  app.cpp             — aplicação: instancia NIC→Protocol→Communicator, stdin→send
                       Suporta broadcast (msg) e unicast (MAC:msg)

---

## Requisitos

- Linux (AF_PACKET exclusivo do kernel Linux)
- `g++` com C++20
- `sudo` para abrir raw sockets

---

## Troubleshooting

| Erro | Causa | Solução |
|------|-------|---------|
| `Operation not permitted` | Sem root | Os targets `make run*` já usam `sudo` |
| `No such device` | Interface incorreta | `ip link show` para listar |
| `[TX] -1 bytes` | Socket não abriu | Verifique interface e permissões |
| Sessão tmux já existe | Sessão anterior ativa | `tmux kill-session -t so2-vms` |
| Teste unicast falha | Interface loopback | Use `-f` para listar interfaces não virtuais |
| Não captura MAC corretamente | Log não foi gravado | Aumente `sleep 2` em `test_unicast.sh` |

