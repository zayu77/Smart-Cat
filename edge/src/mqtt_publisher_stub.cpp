#include "smart_cat/mqtt_publisher.hpp"

#include <stdexcept>
#include <utility>

namespace smart_cat {

std::vector<std::uint8_t> mqtt_encode_remaining_length(std::size_t length) {
    std::vector<std::uint8_t> result;
    do {
        auto byte = static_cast<std::uint8_t>(length % 128U);
        length /= 128U;
        if (length != 0) byte |= 0x80U;
        result.push_back(byte);
    } while (length != 0);
    return result;
}

struct MqttPublisher::Impl { explicit Impl(MqttConfig value) : config(std::move(value)) {} MqttConfig config; };
MqttPublisher::MqttPublisher(MqttConfig config) : impl_(std::make_unique<Impl>(std::move(config))) {}
MqttPublisher::~MqttPublisher() = default;
void MqttPublisher::connect() { throw std::runtime_error("MQTT socket backend is available only on Linux"); }
void MqttPublisher::disconnect() noexcept {}
bool MqttPublisher::is_connected() const noexcept { return false; }
void MqttPublisher::publish(const std::string&, const std::string&) { throw std::runtime_error("MQTT socket backend is available only on Linux"); }

}  // namespace smart_cat
