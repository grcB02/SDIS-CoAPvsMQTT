#include <iostream>
#include <fstream>
#include <cstdlib>
#include <ctime>

int main() {
    const std::string config_path = "meu_mosquitto.conf";
    const std::string log_path = "mosquitto.log";

    // 1. Criar o ficheiro de configuração do broker
    std::ofstream config_file(config_path);
    if (!config_file.is_open()) {
        std::cerr << "Erro ao criar o ficheiro de configuração.\n";
        return 1;
    }

    config_file << "listener 1883\n";
    config_file << "allow_anonymous true\n";
    config_file << "persistence false\n";
    
    // Configuração de Logs: grava no ficheiro e também mostra no ecrã
    config_file << "log_dest file " << log_path << "\n";
    config_file << "log_dest stdout\n";
    config_file << "log_type all\n";
    config_file << "log_timestamp true\n";
    config_file << "log_timestamp_format %Y-%m-%d %H:%M:%S\n";
    config_file.close();

    // 2. Registar no início do log que o teu programa C++ arrancou a sessão
    std::ofstream log_file(log_path, std::ios::app); // std::ios::app acrescenta sem apagar o histórico
    if (log_file.is_open()) {
        std::time_t agora = std::time(nullptr);
        log_file << "\n=== SESSÃO INICIADA PELO C++ EM: " << std::ctime(&agora);
        log_file.close();
    }

    std::cout << "Configuração gerada em: " << config_path << "\n";
    std::cout << "Logs a serem guardados em: " << log_path << "\n";
    std::cout << "A iniciar o servidor Mosquitto (pressione Ctrl+C para parar)...\n\n";

    // 3. Arrancar o broker
    std::string comando = "mosquitto -c " + config_path;
    int resultado = std::system(comando.c_str());

    return resultado;
}