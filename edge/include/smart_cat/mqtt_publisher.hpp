#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace smart_cat {

struct MqttConfig {
    std::string host = "127.0.0.1";
    std::uint16_t port = 1883;
    std::string client_id = "smart-cat-edge";
    std::string username;
    std::string password;
    int qos = 1;
    bool retain = false;
    int keepalive_seconds = 60;
    int connect_timeout_ms = 5000;
};

std::vector<std::uint8_t> mqtt_encode_remaining_length(std::size_t length);

class MqttPublisher {
public:
    explicit MqttPublisher(MqttConfig config);
    ~MqttPublisher();

    MqttPublisher(const MqttPublisher&) = delete;
    MqttPublisher& operator=(const MqttPublisher&) = delete;

    void connect();
    void disconnect() noexcept;
    bool is_connected() const noexcept;
    void publish(const std::string& topic, const std::string& payload);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace smart_cat
