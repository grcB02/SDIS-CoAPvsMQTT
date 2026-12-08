#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace coap_sensor {

struct SensorReading {
    std::vector<std::uint8_t> payload;
    std::uint16_t content_format = 0;
    std::string source;
    std::uint64_t sequence = 0;
    std::chrono::system_clock::time_point received_at;
};

class SensorStore {
  public:
    const SensorReading* latest() const {
        return latest_ ? &latest_.value() : nullptr;
    }

    const SensorReading& update(std::vector<std::uint8_t> payload,
                                std::uint16_t content_format,
                                std::string source);

    std::uint64_t update_count() const { return update_count_; }

  private:
    std::optional<SensorReading> latest_;
    std::uint64_t update_count_ = 0;
};

}  // namespace coap_sensor
