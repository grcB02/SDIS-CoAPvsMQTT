#include "coap_server/config.hpp"

#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <system_error>
#include <utility>

namespace coap_sensor {
namespace {

template <typename T>
bool parse_unsigned(std::string_view text, T& value) {
    if (text.empty()) {
        return false;
    }
    T parsed{};
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, parsed);
    if (result.ec != std::errc{} || result.ptr != end) {
        return false;
    }
    value = parsed;
    return true;
}

bool parse_double(std::string_view text, double& value) {
    if (text.empty()) {
        return false;
    }
    std::string copy(text);
    char* end = nullptr;
    errno = 0;
    const double parsed = std::strtod(copy.c_str(), &end);
    if (errno != 0 || end == copy.c_str() || *end != '\0' ||
        !std::isfinite(parsed)) {
        return false;
    }
    value = parsed;
    return true;
}

bool parse_message_type(std::string_view text, MessageType& type) {
    if (text == "con" || text == "confirmable") {
        type = MessageType::Confirmable;
        return true;
    }
    if (text == "non" || text == "non-confirmable" ||
        text == "nonconfirmable") {
        type = MessageType::NonConfirmable;
        return true;
    }
    return false;
}

bool parse_response_mode(std::string_view text, ResponseMode& mode) {
    if (text == "piggyback" || text == "piggy-backed") {
        mode = ResponseMode::Piggyback;
        return true;
    }
    if (text == "separate" || text == "async" || text == "asynchronous") {
        mode = ResponseMode::Separate;
        return true;
    }
    return false;
}

bool parse_log_level(std::string_view text, LogLevel& level) {
    if (text == "debug") {
        level = LogLevel::Debug;
        return true;
    }
    if (text == "info") {
        level = LogLevel::Info;
        return true;
    }
    if (text == "warn" || text == "warning") {
        level = LogLevel::Warn;
        return true;
    }
    if (text == "error") {
        level = LogLevel::Error;
        return true;
    }
    if (text == "off" || text == "none") {
        level = LogLevel::Off;
        return true;
    }
    return false;
}

bool is_valid_resource_path(const std::string& path) {
    if (path.size() <= 1) {
        return false;
    }
    for (unsigned char character : path) {
        if (character <= 0x20 || character == 0x7f || character == '?' ||
            character == '#') {
            return false;
        }
    }
    return true;
}

std::string normalize_resource_path(std::string path) {
    if (path.empty() || path.front() != '/') {
        path.insert(path.begin(), '/');
    }
    while (path.size() > 1 && path.back() == '/') {
        path.pop_back();
    }
    return path;
}

std::string with_usage(std::string_view program, std::string message) {
    std::ostringstream out;
    out << message << "\n\n" << usage(program);
    return out.str();
}

}  // namespace

std::string usage(std::string_view program) {
    std::ostringstream out;
    out << "Usage: " << program << " [OPTIONS]\n"
        << "\n"
        << "CoAP sensor server: accepts POST /sensor publications and exposes the\n"
        << "latest reading through GET /sensor. GET with Observe:0 subscribes to\n"
        << "notifications. Both CON and NON requests are accepted.\n"
        << "\n"
        << "Network:\n"
        << "  -b, --bind ADDRESS            Local address to bind (default: 0.0.0.0)\n"
        << "  -p, --port PORT               UDP port (default: 5683)\n"
        << "  -r, --resource PATH           Resource path (default: /sensor)\n"
        << "\n"
        << "CoAP behavior:\n"
        << "  -m, --response-mode MODE      piggyback | separate (default: piggyback)\n"
        << "      --separate-delay-ms MS    Delay before a separate response (default: 10)\n"
        << "  -t, --notify-type TYPE        Observe notification type: con | non (default: non)\n"
        << "      --ack-timeout-ms MS       Initial CON ACK timeout, 1000-3600000 (default: 2000)\n"
        << "      --ack-random-factor F     ACK randomization factor (default: 1.5)\n"
        << "      --max-retransmit N        Maximum CON retransmissions, 1-20 (default: 4)\n"
        << "      --max-payload BYTES       Maximum POST payload, 1-1024 (default: 1024)\n"
        << "      --max-age SECONDS         Max-Age on GET responses/notifications (default: 60)\n"
        << "      --default-content-format N Default content format (default: 0 = text/plain)\n"
        << "\n"
        << "Logging:\n"
        << "      --log-level LEVEL         debug | info | warn | error | off (default: info)\n"
        << "      --log-csv PATH            Append per-message records to a CSV file\n"
        << "      --no-log-payload          Omit payload previews from logs\n"
        << "      --log-payload-bytes N     Maximum preview bytes (default: 64)\n"
        << "\n"
        << "Other:\n"
        << "  -h, --help                    Show this help\n"
        << "  -v, --version                 Show version information\n"
        << "\n"
        << "Examples:\n"
        << "  " << program << " --bind 0.0.0.0 --port 5683 --resource /sensor\n"
        << "  " << program << " --response-mode separate --separate-delay-ms 20\n"
        << "  " << program << " --notify-type con --max-age 30\n"
        << "  " << program << " --log-csv coap.csv --log-level debug\n";
    return out.str();
}

const char* to_string(MessageType type) {
    switch (type) {
        case MessageType::Confirmable:
            return "CON";
        case MessageType::NonConfirmable:
            return "NON";
    }
    return "NON";
}

const char* to_string(ResponseMode mode) {
    switch (mode) {
        case ResponseMode::Piggyback:
            return "piggyback";
        case ResponseMode::Separate:
            return "separate";
    }
    return "piggyback";
}

const char* to_string(LogLevel level) {
    switch (level) {
        case LogLevel::Debug:
            return "debug";
        case LogLevel::Info:
            return "info";
        case LogLevel::Warn:
            return "warn";
        case LogLevel::Error:
            return "error";
        case LogLevel::Off:
            return "off";
    }
    return "info";
}

CliResult parse_cli(int argc, char** argv) {
    CliResult result;
    result.config = ServerConfig{};

    const auto fail = [&](std::string message) {
        result.ok = false;
        result.exit_code = 2;
        result.message =
            with_usage(argc > 0 ? argv[0] : "coap_server", std::move(message));
        return result;
    };

    for (int index = 1; index < argc; ++index) {
        std::string argument = argv[index];
        if (argument == "-h" || argument == "--help") {
            result.ok = true;
            result.exit_requested = true;
            result.exit_code = 0;
            result.message = usage(argc > 0 ? argv[0] : "coap_server");
            return result;
        }
        if (argument == "-v" || argument == "--version") {
            result.ok = true;
            result.exit_requested = true;
            result.exit_code = 0;
            result.message = "coap_server 0.1.0";
            return result;
        }

        std::string name;
        std::string value;
        bool has_inline_value = false;

        if (argument.rfind("--", 0) == 0) {
            name = argument.substr(2);
            const auto equals = name.find('=');
            if (equals != std::string::npos) {
                value = name.substr(equals + 1);
                name = name.substr(0, equals);
                has_inline_value = true;
            }
        } else if (argument.size() == 2 && argument.front() == '-') {
            switch (argument[1]) {
                case 'b':
                    name = "bind";
                    break;
                case 'p':
                    name = "port";
                    break;
                case 'r':
                    name = "resource";
                    break;
                case 'm':
                    name = "response-mode";
                    break;
                case 't':
                    name = "notify-type";
                    break;
                default:
                    return fail("unknown option '" + argument + "'");
            }
        } else {
            return fail("unexpected argument '" + argument + "'");
        }

        const auto take_value = [&]() -> bool {
            if (has_inline_value) {
                return true;
            }
            if (index + 1 >= argc) {
                return false;
            }
            value = argv[++index];
            return true;
        };

        if (name == "no-log-payload") {
            if (has_inline_value) {
                return fail("option '--no-log-payload' does not take a value");
            }
            result.config.log_payload = false;
            continue;
        }

        const auto requires_value = [](const std::string& option) {
            return option == "bind" || option == "port" ||
                   option == "resource" || option == "response-mode" ||
                   option == "separate-delay-ms" ||
                   option == "notify-type" || option == "ack-timeout-ms" ||
                   option == "ack-random-factor" ||
                   option == "max-retransmit" || option == "max-payload" ||
                   option == "max-age" ||
                   option == "default-content-format" ||
                   option == "log-level" || option == "log-csv" ||
                   option == "log-payload-bytes";
        };

        if (!requires_value(name)) {
            return fail("unknown option '--" + name + "'");
        }

        if (!take_value()) {
            return fail("option '--" + name + "' requires a value");
        }

        if (name == "bind") {
            result.config.bind_address = value;
        } else if (name == "port") {
            if (!parse_unsigned(value, result.config.port)) {
                return fail("invalid port '" + value + "'");
            }
        } else if (name == "resource") {
            result.config.resource_path = value;
        } else if (name == "response-mode") {
            if (!parse_response_mode(value, result.config.response_mode)) {
                return fail("invalid response mode '" + value +
                            "' (expected piggyback or separate)");
            }
        } else if (name == "separate-delay-ms") {
            if (!parse_unsigned(value, result.config.separate_delay_ms)) {
                return fail("invalid separate delay '" + value + "'");
            }
        } else if (name == "notify-type") {
            if (!parse_message_type(value, result.config.notification_type)) {
                return fail("invalid notification type '" + value +
                            "' (expected con or non)");
            }
        } else if (name == "ack-timeout-ms") {
            if (!parse_unsigned(value, result.config.ack_timeout_ms)) {
                return fail("invalid ACK timeout '" + value + "'");
            }
        } else if (name == "ack-random-factor") {
            if (!parse_double(value, result.config.ack_random_factor)) {
                return fail("invalid ACK random factor '" + value + "'");
            }
        } else if (name == "max-retransmit") {
            if (!parse_unsigned(value, result.config.max_retransmit)) {
                return fail("invalid maximum retransmit count '" + value + "'");
            }
        } else if (name == "max-payload") {
            if (!parse_unsigned(value, result.config.max_payload_bytes)) {
                return fail("invalid maximum payload size '" + value + "'");
            }
        } else if (name == "max-age") {
            if (!parse_unsigned(value, result.config.max_age_seconds)) {
                return fail("invalid Max-Age value '" + value + "'");
            }
        } else if (name == "default-content-format") {
            if (!parse_unsigned(value, result.config.default_content_format)) {
                return fail("invalid default content format '" + value + "'");
            }
        } else if (name == "log-level") {
            if (!parse_log_level(value, result.config.log_level)) {
                return fail("invalid log level '" + value + "'");
            }
        } else if (name == "log-csv") {
            result.config.log_csv_path = value;
        } else if (name == "log-payload-bytes") {
            if (!parse_unsigned(value, result.config.log_payload_max_bytes)) {
                return fail("invalid log payload size '" + value + "'");
            }
        } else {
            return fail("unknown option '--" + name + "'");
        }
    }

    if (result.config.bind_address.empty()) {
        return fail("bind address must not be empty");
    }
    if (result.config.port == 0) {
        return fail("port must be between 1 and 65535");
    }
    if (result.config.resource_path.empty()) {
        return fail("resource path must not be empty");
    }
    result.config.resource_path =
        normalize_resource_path(result.config.resource_path);
    if (!is_valid_resource_path(result.config.resource_path)) {
        return fail("invalid resource path '" + result.config.resource_path +
                    "'");
    }
    if (result.config.ack_timeout_ms < 1000 ||
        result.config.ack_timeout_ms > 3600000U) {
        return fail(
            "ACK timeout must be between 1000 and 3600000 ms "
            "(libcoap requires at least one second)");
    }
    if (result.config.ack_random_factor < 1.0 ||
        result.config.ack_random_factor > 10.0) {
        return fail("ACK random factor must be between 1.0 and 10.0");
    }
    if (result.config.max_retransmit < 1 ||
        result.config.max_retransmit > 20) {
        return fail("maximum retransmit count must be between 1 and 20");
    }
    if (result.config.max_payload_bytes == 0 ||
        result.config.max_payload_bytes > 1024U) {
        return fail("maximum payload must be between 1 and 1024 bytes");
    }
    if (result.config.separate_delay_ms == 0 ||
        result.config.separate_delay_ms > 60000U) {
        return fail("separate response delay must be between 1 and 60000 ms");
    }
    if (result.config.log_payload_max_bytes > 4096U) {
        return fail("log payload preview must be at most 4096 bytes");
    }

    result.ok = true;
    return result;
}

}  // namespace coap_sensor
