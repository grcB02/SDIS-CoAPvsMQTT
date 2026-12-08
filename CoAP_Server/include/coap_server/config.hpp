#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace coap_sensor {

/// CoAP message type used by the server for Observe notifications.
/// CON/NON requests from nodes are always accepted; this setting only affects
/// server-initiated notifications.
enum class MessageType {
    Confirmable,
    NonConfirmable,
};

/// How responses to requests are sent.
enum class ResponseMode {
    /// CON request -> piggybacked ACK; NON request -> NON response.
    Piggyback,
    /// CON request -> empty ACK, then a separate CON response.
    /// NON request -> NON response.
    Separate,
};

enum class LogLevel {
    Debug,
    Info,
    Warn,
    Error,
    Off,
};

struct ServerConfig {
    std::string bind_address = "0.0.0.0";
    std::uint16_t port = 5683;
    std::string resource_path = "/sensor";

    ResponseMode response_mode = ResponseMode::Piggyback;
    std::uint32_t separate_delay_ms = 10;

    // Message type used for Observe notifications (RFC 7641).
    MessageType notification_type = MessageType::NonConfirmable;

    // RFC 7252 transmission parameters for confirmable messages.
    std::uint32_t ack_timeout_ms = 2000;
    double ack_random_factor = 1.5;
    std::uint16_t max_retransmit = 4;

    std::size_t max_payload_bytes = 1024;
    std::uint32_t max_age_seconds = 60;
    std::uint16_t default_content_format = 0;

    LogLevel log_level = LogLevel::Info;
    std::string log_csv_path;
    bool log_payload = true;
    std::size_t log_payload_max_bytes = 64;
};

struct CliResult {
    bool ok = false;
    bool exit_requested = false;
    int exit_code = 0;
    ServerConfig config;
    std::string message;
};

CliResult parse_cli(int argc, char** argv);
std::string usage(std::string_view program);

const char* to_string(MessageType type);
const char* to_string(ResponseMode mode);
const char* to_string(LogLevel level);

}  // namespace coap_sensor
