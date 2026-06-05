#pragma once

#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <cstdint>
#include <stdexcept>

// Configuração de um componente para teste
struct ComponentConfig {
    int vm_id;
    std::string name;
    uint16_t port;
    int num_messages;
    int dst_vm;           // VM destino para envio (-1 = não envia)
    uint16_t dst_port;    // Porta destino
    int msg_count;        // Quantidade de mensagens a enviar (0 = apenas recebe)
    int delay_ms;         // Delay entre mensagens em ms
};

// Classe para ler configurações de teste a partir de CSV
class TestConfig {
public:
    TestConfig() = default;

    // Carrega configurações de um arquivo CSV
    // Formato esperado:
    // vm_id,component_name,port,num_messages,dst_vm,dst_port,msg_count,delay_ms
    // 1,sensor,5001,5,2,5002,1,1
    // 2,ecu,5002,5,1,5001,0,0
    void load_from_csv(const std::string& filepath) {
        std::ifstream file(filepath);
        if (!file.is_open()) {
            throw std::runtime_error("Não foi possível abrir arquivo: " + filepath);
        }

        std::string line;
        int linenum = 0;

        // Pular cabeçalho
        if (!std::getline(file, line)) {
            throw std::runtime_error("Arquivo CSV vazio");
        }
        linenum++;

        // Ler linhas de dados
        while (std::getline(file, line)) {
            linenum++;
            if (line.empty() || line[0] == '#') continue;

            std::stringstream ss(line);
            std::string token;
            ComponentConfig cfg{};

            try {
                // vm_id
                if (!std::getline(ss, token, ',')) throw std::runtime_error("vm_id ausente");
                cfg.vm_id = std::stoi(token);

                // component_name
                if (!std::getline(ss, token, ',')) throw std::runtime_error("component_name ausente");
                cfg.name = token;

                // port
                if (!std::getline(ss, token, ',')) throw std::runtime_error("port ausente");
                cfg.port = (uint16_t)std::stoi(token);

                // num_messages
                if (!std::getline(ss, token, ',')) throw std::runtime_error("num_messages ausente");
                cfg.num_messages = std::stoi(token);

                // dst_vm
                if (!std::getline(ss, token, ',')) throw std::runtime_error("dst_vm ausente");
                cfg.dst_vm = std::stoi(token);

                // dst_port
                if (!std::getline(ss, token, ',')) throw std::runtime_error("dst_port ausente");
                cfg.dst_port = (uint16_t)std::stoi(token);

                // msg_count
                if (!std::getline(ss, token, ',')) throw std::runtime_error("msg_count ausente");
                cfg.msg_count = std::stoi(token);

                // delay_ms
                if (!std::getline(ss, token, ',')) throw std::runtime_error("delay_ms ausente");
                cfg.delay_ms = std::stoi(token);

                configs.push_back(cfg);

            } catch (const std::exception& e) {
                throw std::runtime_error("Erro parsing linha " + std::to_string(linenum) + ": " + 
                                        std::string(e.what()));
            }
        }

        file.close();
    }

    // Retorna todas as configurações
    const std::vector<ComponentConfig>& get_configs() const {
        return configs;
    }

    // Retorna configuração para um vm_id específico
    const ComponentConfig* find_config(int vm_id, const std::string& component_name) const {
        for (const auto& cfg : configs) {
            if (cfg.vm_id == vm_id && cfg.name == component_name) {
                return &cfg;
            }
        }
        return nullptr;
    }

    // Printa todas as configurações carregadas
    void print() const {
        printf("=== Configurações de Teste Carregadas ===\n");
        printf("%-6s %-12s %-8s %-12s %-7s %-9s %-9s %-10s\n",
               "VM", "Component", "Port", "NumMsg", "DstVM", "DstPort", "MsgCount", "DelayMs");
        printf("-----------------------------------------------------------------------------------\n");
        for (const auto& cfg : configs) {
            printf("%-6d %-12s %-8d %-12d %-7d %-9d %-9d %-10d\n",
                   cfg.vm_id, cfg.name.c_str(), cfg.port, cfg.num_messages,
                   cfg.dst_vm, cfg.dst_port, cfg.msg_count, cfg.delay_ms);
        }
        printf("\n");
    }

private:
    std::vector<ComponentConfig> configs;
};
