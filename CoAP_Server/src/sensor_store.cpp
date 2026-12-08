#include "coap_server/sensor_store.hpp"

#include <utility>

namespace coap_sensor {

const SensorReading& SensorStore::update(std::vector<std::uint8_t> payload,
                                         std::uint16_t content_format,
                                         std::string source) {
    ++update_count_;
    latest_ = SensorReading{
        .payload = std::move(payload),
        .content_format = content_format,
        .source = std::move(source),
        .sequence = update_count_,
        .received_at = std::chrono::system_clock::now(),
    };
    return latest_.value();
}

}  // namespace coap_sensor
