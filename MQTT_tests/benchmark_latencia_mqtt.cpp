#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

struct ResultadoLatencia {
    int clientes;
    int recetores;
    int qos;
    int payload_size;
    int mensagens_recebidas;
    double latencia_media_ms;
    double latencia_min_ms;
    double latencia_max_ms;
    double latencia_p95_ms;
    double jitter_ms;
};

void dormir_ms(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

bool eh_numero(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

bool ficheiro_existe(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

std::string resolver_raiz() {
    if (ficheiro_existe("../node_client.py")) {
        return "..";
    }
    return ".";
}

pid_t encontrar_pid_mosquitto() {
    DIR* dir = opendir("/proc");
    if (!dir) return -1;

    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (entry->d_type != DT_DIR) continue;
        std::string pid_str(entry->d_name);
        if (!eh_numero(pid_str)) continue;

        std::ifstream comm_file("/proc/" + pid_str + "/comm");
        std::string comm;
        if (std::getline(comm_file, comm) && comm == "mosquitto") {
            closedir(dir);
            return static_cast<pid_t>(std::stoi(pid_str));
        }
    }
    closedir(dir);
    return -1;
}

pid_t iniciar_broker(const std::string& raiz, int port) {
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (!freopen("/dev/null", "w", stdout)) _exit(127);
        if (!freopen("/dev/null", "w", stderr)) _exit(127);

        std::string broker_dir = raiz + "/MQTT_broker";
        if (ficheiro_existe(broker_dir + "/Makefile")) {
            if (chdir(broker_dir.c_str()) == 0) {
                execlp("make", "make", "run", nullptr);
            }
        }
        std::string port_str = std::to_string(port);
        execlp("mosquitto", "mosquitto", "-p", port_str.c_str(), nullptr);
        _exit(127);
    }
    return pid;
}

pid_t iniciar_recetor(const std::string& raiz, const std::string& host, int port, int qos, const std::string& out_csv) {
    pid_t pid = fork();
    if (pid == 0) {
        if (!freopen("/dev/null", "w", stdout)) _exit(127);
        if (!freopen("/dev/null", "w", stderr)) _exit(127);

        std::string script = raiz + "/node_receiver_mqtt.py";
        std::string port_str = std::to_string(port);
        std::string qos_str = std::to_string(qos);

        execlp("python3", "python3", script.c_str(),
               "--host", host.c_str(),
               "--port", port_str.c_str(),
               "--topic", "sensor/dados",
               "--qos", qos_str.c_str(),
               "--output", out_csv.c_str(),
               nullptr);
        _exit(127);
    }
    return pid;
}

pid_t iniciar_cliente(const std::string& raiz, const std::string& host, int port, int qos, int payload_size, int count, double interval, const std::string& out_csv) {
    pid_t pid = fork();
    if (pid == 0) {
        if (!freopen("/dev/null", "w", stdout)) _exit(127);
        if (!freopen("/dev/null", "w", stderr)) _exit(127);

        std::string script = raiz + "/node_client.py";
        std::string port_str = std::to_string(port);
        std::string qos_str = std::to_string(qos);
        std::string size_str = std::to_string(payload_size);
        std::string count_str = std::to_string(count);
        std::string int_str = std::to_string(interval);

        execlp("python3", "python3", script.c_str(),
               "--protocol", "mqtt",
               "--host", host.c_str(),
               "--port", port_str.c_str(),
               "--topic", "sensor/dados",
               "--qos", qos_str.c_str(),
               "--payload-size", size_str.c_str(),
               "--count", count_str.c_str(),
               "--interval", int_str.c_str(),
               "--output", out_csv.c_str(),
               nullptr);
        _exit(127);
    }
    return pid;
}

void parar_processo(pid_t pid, int sig) {
    if (pid <= 0) return;
    kill(pid, sig);
    for (int i = 0; i < 40; ++i) {
        int status = 0;
        pid_t res = waitpid(pid, &status, WNOHANG);
        if (res == pid || res == -1) return;
        dormir_ms(25);
    }
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
}

// Lê as latências registadas pelos recetores (deteta automaticamente a coluna de latência no CSV)
std::vector<double> ler_latencias_csvs(const std::vector<std::string>& ficheiros) {
    std::vector<double> latencias;

    for (const auto& path : ficheiros) {
        std::ifstream f(path);
        if (!f.is_open()) continue;

        std::string header_line;
        if (!std::getline(f, header_line)) continue;

        std::stringstream hss(header_line);
        std::string col;
        int col_idx = 0;
        int target_idx = -1;
        bool em_segundos = false;

        while (std::getline(hss, col, ',')) {
            std::string lower = col;
            std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
            if (lower.find("latenc") != std::string::npos || lower.find("rtt") != std::string::npos || lower.find("delay") != std::string::npos) {
                target_idx = col_idx;
                if (lower.find("(s)") != std::string::npos || lower.find("_s") != std::string::npos) {
                    em_segundos = true;
                }
                break;
            }
            ++col_idx;
        }

        if (target_idx == -1) continue;

        std::string line;
        while (std::getline(f, line)) {
            if (line.empty()) continue;
            std::stringstream lss(line);
            std::string cell;
            int idx = 0;
            while (std::getline(lss, cell, ',')) {
                if (idx == target_idx) {
                    try {
                        double val = std::stod(cell);
                        if (em_segundos) val *= 1000.0;
                        if (val >= 0.0) latencias.push_back(val);
                    } catch (...) {}
                    break;
                }
                ++idx;
            }
        }
    }
    return latencias;
}

void exportar_csv(const std::vector<ResultadoLatencia>& resultados, const std::string& filename) {
    std::ofstream f(filename);
    f << "Clientes (N),Recetores (M),QoS,Payload (B),Mensagens Recebidas,"
      << "Latência Média (ms),Latência Mín (ms),Latência Máx (ms),Latência P95 (ms),Jitter (ms)\n";

    f << std::fixed << std::setprecision(3);
    for (const auto& r : resultados) {
        f << r.clientes << ","
          << r.recetores << ","
          << r.qos << ","
          << r.payload_size << ","
          << r.mensagens_recebidas << ","
          << r.latencia_media_ms << ","
          << r.latencia_min_ms << ","
          << r.latencia_max_ms << ","
          << r.latencia_p95_ms << ","
          << r.jitter_ms << "\n";
    }
    std::cout << "\n[OK] CSV de latência guardado em: " << filename << "\n";
}

int main(int argc, char* argv[]) {
    std::string raiz = resolver_raiz();
    int n_max = 10;
    int m_max = 10;
    int qos = 1;
    int payload_size = 85;
    int count = 2;           // mensagens enviadas por cliente em cada combinação
    double interval = 0.02;   // 20ms entre mensagens
    std::string host = "localhost";
    int port = 1883;
    std::string output = raiz + "/Logs_MQTT/latencia_broker_mqtt.csv";

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--n-max" && i + 1 < argc) n_max = std::stoi(argv[++i]);
        else if (arg == "--m-max" && i + 1 < argc) m_max = std::stoi(argv[++i]);
        else if (arg == "--qos" && i + 1 < argc) qos = std::stoi(argv[++i]);
        else if (arg == "--payload-size" && i + 1 < argc) payload_size = std::stoi(argv[++i]);
        else if (arg == "--count" && i + 1 < argc) count = std::stoi(argv[++i]);
        else if (arg == "--interval" && i + 1 < argc) interval = std::stod(argv[++i]);
        else if (arg == "--host" && i + 1 < argc) host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) port = std::stoi(argv[++i]);
        else if (arg == "--output" && i + 1 < argc) output = argv[++i];
    }

    std::string temp_dir = raiz + "/Logs_MQTT/temp_latencia";
    mkdir((raiz + "/Logs_MQTT").c_str(), 0755);
    mkdir(temp_dir.c_str(), 0755);

    // 1. Limpar broker antigo e abrir o broker UMA única vez
    pid_t antigo = encontrar_pid_mosquitto();
    if (antigo > 0) {
        kill(antigo, SIGTERM);
        dormir_ms(300);
    }

    std::cout << "1. A abrir o Broker Mosquitto...\n";
    pid_t broker_pgid = iniciar_broker(raiz, port);

    pid_t mosq_pid = -1;
    for (int tentativa = 0; tentativa < 50; ++tentativa) {
        dormir_ms(100);
        mosq_pid = encontrar_pid_mosquitto();
        if (mosq_pid > 0) break;
    }

    if (mosq_pid <= 0) {
        std::cerr << "[ERRO] Não foi possível encontrar o processo 'mosquitto'.\n";
        return 1;
    }

    std::vector<ResultadoLatencia> resultados;
    resultados.reserve(n_max * m_max);

    std::cout << "2. A medir latência end-to-end (1.." << n_max << " clientes x 1.." << m_max << " recetores)...\n";

    // 2. Loops N clientes x M recetores
    for (int n = 1; n <= n_max; ++n) {
        for (int m = 1; m <= m_max; ++m) {
            std::vector<pid_t> rec_pids;
            std::vector<pid_t> cli_pids;
            std::vector<std::string> rec_csvs;

            // Iniciar M recetores com ficheiros CSV limpos para esta combinação
            for (int r = 1; r <= m; ++r) {
                std::string out_rec = temp_dir + "/rec_" + std::to_string(r) + ".csv";
                std::remove(out_rec.c_str());
                rec_csvs.push_back(out_rec);
                rec_pids.push_back(iniciar_recetor(raiz, host, port, qos, out_rec));
            }

            dormir_ms(250); // garantir subscrições ativas antes dos clientes enviarem

            // Iniciar N clientes e aguardar que terminem o envio das 'count' mensagens
            for (int c = 1; c <= n; ++c) {
                std::string out_cli = temp_dir + "/cli_" + std::to_string(c) + ".csv";
                std::remove(out_cli.c_str());
                cli_pids.push_back(iniciar_cliente(raiz, host, port, qos, payload_size, count, interval, out_cli));
            }

            for (pid_t cpid : cli_pids) {
                waitpid(cpid, nullptr, 0);
            }

            dormir_ms(200); // drenar últimas entregas aos recetores

            // Parar recetores com SIGINT para forçar o flush dos CSVs
            for (pid_t rpid : rec_pids) {
                parar_processo(rpid, SIGINT);
            }

            // Ler e calcular estatísticas de latência
            std::vector<double> lats = ler_latencias_csvs(rec_csvs);
            double media = 0.0, lmin = 0.0, lmax = 0.0, p95 = 0.0, jitter = 0.0;

            if (!lats.empty()) {
                std::sort(lats.begin(), lats.end());
                media = std::accumulate(lats.begin(), lats.end(), 0.0) / lats.size();
                lmin = lats.front();
                lmax = lats.back();
                size_t idx_p95 = static_cast<size_t>(std::ceil(0.95 * lats.size())) - 1;
                p95 = lats[std::min(idx_p95, lats.size() - 1)];

                double sq_diff = 0.0;
                for (double v : lats) sq_diff += (v - media) * (v - media);
                jitter = std::sqrt(sq_diff / lats.size());
            }

            resultados.push_back(ResultadoLatencia{
                n, m, qos, payload_size, static_cast<int>(lats.size()),
                media, lmin, lmax, p95, jitter
            });

            std::cout << "[" << n << " cli x " << m << " rec] "
                      << std::fixed << std::setprecision(2)
                      << "Msgs = " << lats.size()
                      << " | Média = " << media << " ms"
                      << " | P95 = " << p95 << " ms"
                      << " | Jitter = " << jitter << " ms\n";
        }
    }

    // 3. Fechar broker no final
    if (broker_pgid > 0) {
        killpg(broker_pgid, SIGTERM);
        waitpid(broker_pgid, nullptr, WNOHANG);
    }
    kill(mosq_pid, SIGTERM);

    exportar_csv(resultados, output);
    return 0;
}
