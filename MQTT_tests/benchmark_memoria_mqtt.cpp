#include <algorithm>
#include <chrono>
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

struct ResultadoCenario {
    int clientes;
    int recetores;
    int qos;
    int payload_size;
    double rss_kb;
    double rss_mb;
    double cpu_pct;
    int threads;
};

struct ProcStats {
    double rss_kb = 0.0;
    int threads = 0;
    unsigned long long cpu_ticks = 0;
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

bool ler_metricas_proc(pid_t pid, ProcStats& stats) {
    std::ifstream status_file("/proc/" + std::to_string(pid) + "/status");
    if (!status_file.is_open()) return false;

    std::string linha;
    while (std::getline(status_file, linha)) {
        if (linha.rfind("VmRSS:", 0) == 0) {
            std::istringstream iss(linha.substr(6));
            iss >> stats.rss_kb;
        } else if (linha.rfind("Threads:", 0) == 0) {
            std::istringstream iss(linha.substr(8));
            iss >> stats.threads;
        }
    }

    std::ifstream stat_file("/proc/" + std::to_string(pid) + "/stat");
    if (stat_file.is_open()) {
        std::string stat_line;
        std::getline(stat_file, stat_line);
        size_t rparen = stat_line.rfind(')');
        if (rparen != std::string::npos && rparen + 2 < stat_line.size()) {
            std::istringstream iss(stat_line.substr(rparen + 2));
            std::string token;
            unsigned long long utime = 0, stime = 0;
            for (int i = 0; i <= 12 && (iss >> token); ++i) {
                if (i == 11) utime = std::stoull(token);
                if (i == 12) stime = std::stoull(token);
            }
            stats.cpu_ticks = utime + stime;
        }
    }
    return true;
}

unsigned long long ler_cpu_total_sistema() {
    std::ifstream f("/proc/stat");
    std::string cpu_label;
    unsigned long long val, total = 0;
    if (f >> cpu_label && cpu_label == "cpu") {
        while (f >> val) total += val;
    }
    return total;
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

void parar_processo(pid_t pid, int sig) {
    if (pid <= 0) return;
    kill(pid, sig);
    for (int i = 0; i < 20; ++i) {
        int status = 0;
        pid_t res = waitpid(pid, &status, WNOHANG);
        if (res == pid || res == -1) return;
        dormir_ms(25);
    }
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
}

void exportar_csv(const std::vector<ResultadoCenario>& resultados, const std::string& filename) {
    std::ofstream f(filename);
    f << "Clientes (N),Recetores (M),QoS,Payload (B),RSS Pico (KB),RSS Pico (MB),CPU Médio (%),Threads Máx\n";

    f << std::fixed << std::setprecision(2);
    for (const auto& r : resultados) {
        f << r.clientes << ","
          << r.recetores << ","
          << r.qos << ","
          << r.payload_size << ","
          << r.rss_kb << ","
          << std::setprecision(3) << r.rss_mb << std::setprecision(2) << ","
          << r.cpu_pct << ","
          << r.threads << "\n";
    }
    std::cout << "\n[OK] CSV guardado em: " << filename << "\n";
}

int main(int argc, char* argv[]) {
    std::string raiz = resolver_raiz();
    int n_max = 10;
    int m_max = 10;
    int qos = 1;
    int payload_size = 85;
    int count = 1000000;      // envia continuamente enquanto o benchmark corre
    double interval = 0.05;   // 1 msg a cada 50ms por cliente
    std::string host = "localhost";
    int port = 1883;
    std::string output = raiz + "/Logs_MQTT/memoria_broker_mqtt.csv";

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--n-max" && i + 1 < argc) n_max = std::stoi(argv[++i]);
        else if (arg == "--m-max" && i + 1 < argc) m_max = std::stoi(argv[++i]);
        else if (arg == "--qos" && i + 1 < argc) qos = std::stoi(argv[++i]);
        else if (arg == "--payload-size" && i + 1 < argc) payload_size = std::stoi(argv[++i]);
        else if (arg == "--interval" && i + 1 < argc) interval = std::stod(argv[++i]);
        else if (arg == "--host" && i + 1 < argc) host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) port = std::stoi(argv[++i]);
        else if (arg == "--output" && i + 1 < argc) output = argv[++i];
    }

    std::string temp_dir = raiz + "/Logs_MQTT/temp_memoria";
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

    // 2. Iniciar os N clientes (emissores) e depois os M recetores (subscritores)
    std::cout << "2. A iniciar " << n_max << " clientes e " << m_max << " recetores...\n";
    std::vector<pid_t> cli_pids(n_max + 1, -1);
    std::vector<pid_t> rec_pids(m_max + 1, -1);

    for (int n = 1; n <= n_max; ++n) {
        std::string out_cli = temp_dir + "/cli_" + std::to_string(n) + ".csv";
        cli_pids[n] = iniciar_cliente(raiz, host, port, qos, payload_size, count, interval, out_cli);
    }

    for (int m = 1; m <= m_max; ++m) {
        std::string out_rec = temp_dir + "/rec_" + std::to_string(m) + ".csv";
        rec_pids[m] = iniciar_recetor(raiz, host, port, qos, out_rec);
    }

    dormir_ms(800); // dar tempo a todos para ligarem ao broker

    long num_cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (num_cpus <= 0) num_cpus = 1;

    std::vector<ResultadoCenario> resultados;
    resultados.reserve(n_max * m_max);

    std::cout << "3. A medir recursos no broker (1.." << n_max << " clientes x 1.." << m_max << " recetores)...\n";

    // 3. Dois loops for: 1 para os clientes e outro para os recetores
    for (int n = 1; n <= n_max; ++n) {
        for (int m = 1; m <= m_max; ++m) {
            // Garante que os clientes 1..n e recetores 1..m estão ativos
            // e termina os excedentes (n+1..n_max e m+1..m_max) à medida que o loop avança
            for (int c = 1; c <= n_max; ++c) {
                if (c <= n && cli_pids[c] <= 0) {
                    std::string out_cli = temp_dir + "/cli_" + std::to_string(c) + ".csv";
                    cli_pids[c] = iniciar_cliente(raiz, host, port, qos, payload_size, count, interval, out_cli);
                } else if (c > n && cli_pids[c] > 0) {
                    parar_processo(cli_pids[c], SIGTERM);
                    cli_pids[c] = -1;
                }
            }

            for (int r = 1; r <= m_max; ++r) {
                if (r <= m && rec_pids[r] <= 0) {
                    std::string out_rec = temp_dir + "/rec_" + std::to_string(r) + ".csv";
                    rec_pids[r] = iniciar_recetor(raiz, host, port, qos, out_rec);
                } else if (r > m && rec_pids[r] > 0) {
                    parar_processo(rec_pids[r], SIGINT);
                    rec_pids[r] = -1;
                }
            }

            dormir_ms(150); // estabilizar tráfego para a combinação (n, m)

            // Medição rápida (3 amostras em ~300ms)
            ProcStats prev_proc;
            ler_metricas_proc(mosq_pid, prev_proc);
            unsigned long long prev_sys = ler_cpu_total_sistema();

            double max_rss = prev_proc.rss_kb;
            int max_threads = prev_proc.threads;
            std::vector<double> cpus;

            for (int s = 0; s < 3; ++s) {
                dormir_ms(100);
                ProcStats cur_proc;
                if (ler_metricas_proc(mosq_pid, cur_proc)) {
                    max_rss = std::max(max_rss, cur_proc.rss_kb);
                    max_threads = std::max(max_threads, cur_proc.threads);

                    unsigned long long cur_sys = ler_cpu_total_sistema();
                    unsigned long long d_sys = cur_sys - prev_sys;
                    unsigned long long d_proc = cur_proc.cpu_ticks - prev_proc.cpu_ticks;
                    if (d_sys > 0) {
                        cpus.push_back((static_cast<double>(d_proc) / d_sys) * 100.0 * num_cpus);
                    }
                    prev_proc = cur_proc;
                    prev_sys = cur_sys;
                }
            }

            double cpu_media = cpus.empty() ? 0.0 : std::accumulate(cpus.begin(), cpus.end(), 0.0) / cpus.size();

            resultados.push_back(ResultadoCenario{
                n, m, qos, payload_size, max_rss, max_rss / 1024.0, cpu_media, max_threads
            });

            std::cout << "[" << n << " cli x " << m << " rec] "
                      << std::fixed << std::setprecision(1)
                      << "RSS = " << max_rss << " KB | CPU = " << cpu_media
                      << "% | Threads = " << max_threads << "\n";
        }
    }

    // 4. Limpar tudo no final
    for (int c = 1; c <= n_max; ++c) parar_processo(cli_pids[c], SIGTERM);
    for (int r = 1; r <= m_max; ++r) parar_processo(rec_pids[r], SIGINT);
    if (broker_pgid > 0) {
        killpg(broker_pgid, SIGTERM);
        waitpid(broker_pgid, nullptr, WNOHANG);
    }
    kill(mosq_pid, SIGTERM);

    exportar_csv(resultados, output);
    return 0;
}
