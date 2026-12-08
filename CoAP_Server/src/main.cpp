#include <atomic>
#include <csignal>
#include <iostream>
#include <sstream>

#include <coap3/coap.h>

#include "coap_server/config.hpp"
#include "coap_server/logger.hpp"
#include "coap_server/sensor_store.hpp"
#include "coap_server/server.hpp"

namespace {

std::atomic<bool> g_stop_requested{false};

extern "C" void handle_signal(int /*signal*/) {
    g_stop_requested.store(true, std::memory_order_relaxed);
}

}  // namespace

int main(int argc, char** argv) {
    const coap_sensor::CliResult cli = coap_sensor::parse_cli(argc, argv);
    if (!cli.ok) {
        std::cerr << cli.message << '\n';
        return cli.exit_code;
    }
    if (cli.exit_requested) {
        std::cout << cli.message << '\n';
        return cli.exit_code;
    }

    coap_sensor::Logger logger(cli.config.log_level, cli.config.log_payload);
    if (!cli.config.log_csv_path.empty()) {
        std::string error;
        if (!logger.open_csv(cli.config.log_csv_path, error)) {
            std::cerr << "error: " << error << '\n';
            return 1;
        }
        logger.log(coap_sensor::LogLevel::Info,
                   "message CSV log: " + cli.config.log_csv_path);
    }

    std::ostringstream summary;
    summary << "configuration: bind=" << cli.config.bind_address
            << " port=" << cli.config.port
            << " resource=" << cli.config.resource_path
            << " response_mode="
            << coap_sensor::to_string(cli.config.response_mode)
            << " separate_delay_ms=" << cli.config.separate_delay_ms
            << " notify_type="
            << coap_sensor::to_string(cli.config.notification_type)
            << " ack_timeout_ms=" << cli.config.ack_timeout_ms
            << " ack_random_factor=" << cli.config.ack_random_factor
            << " max_retransmit=" << cli.config.max_retransmit
            << " max_payload=" << cli.config.max_payload_bytes
            << " max_age=" << cli.config.max_age_seconds
            << " default_content_format="
            << cli.config.default_content_format
            << " log_level=" << coap_sensor::to_string(cli.config.log_level);
    logger.log(coap_sensor::LogLevel::Info, summary.str());
    logger.log(coap_sensor::LogLevel::Info,
               "accepting both CON and NON requests from nodes; "
               "GET Observe subscriptions are notified after each POST");

    struct sigaction action {};
    action.sa_handler = handle_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);
    std::signal(SIGPIPE, SIG_IGN);

    coap_sensor::SensorStore store;
    coap_sensor::Server server(cli.config, store, logger);

    std::string error;
    if (!server.start(error)) {
        std::cerr << "error: startup failed: " << error << '\n';
        return 1;
    }

    const int result = server.run(g_stop_requested);
    if (result != 0) {
        std::cerr << "error: server event loop stopped unexpectedly\n";
    }

    std::ostringstream shutdown;
    shutdown << "shutdown complete; readings received="
             << store.update_count();
    logger.log(coap_sensor::LogLevel::Info, shutdown.str());
    return result;
}
