#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>

#include "coap_server/config.hpp"

namespace coap_sensor {

struct MessageRecord {
    std::chrono::system_clock::time_point when;
    std::string event;  // rx, tx, ack
    std::string peer;
    std::string type;  // CON, NON, ACK, RST
    std::string code;  // POST, GET, 2.04, 0.00, ...
    std::string uri;
    std::uint16_t mid = 0;
    std::string token;
    std::size_t payload_bytes = 0;
    std::int64_t content_format = -1;
    std::string payload_preview;
};

std::string payload_preview(const std::uint8_t* data, std::size_t length,
                            std::size_t max_bytes);

class Logger {
  public:
    Logger(LogLevel level, bool log_payload);

    bool open_csv(const std::string& path, std::string& error);
    void log(LogLevel level, std::string_view message);
    void message(const MessageRecord& record);

    LogLevel level() const { return level_; }

  private:
    void write_stdout(LogLevel level, std::string_view message);
    void write_csv(const MessageRecord& record);

    LogLevel level_;
    bool log_payload_;
    std::ofstream csv_;
    std::mutex mutex_;
};

}  // namespace coap_sensor
