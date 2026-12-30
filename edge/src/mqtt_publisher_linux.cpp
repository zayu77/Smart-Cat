#include "smart_cat/mqtt_publisher.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace smart_cat {
namespace {

void append_u16(std::vector<std::uint8_t>& bytes, std::size_t value) {
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
    bytes.push_back(static_cast<std::uint8_t>(value & 0xffU));
}

void append_string(std::vector<std::uint8_t>& bytes, const std::string& value) {
    if (value.size() > 0xffffU) throw std::invalid_argument("MQTT UTF-8 field is too long");
    append_u16(bytes, value.size());
    bytes.insert(bytes.end(), value.begin(), value.end());
}

void send_all(int fd, const std::vector<std::uint8_t>& bytes) {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const auto result = ::send(fd, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) throw std::runtime_error(std::string("MQTT send failed: ") + std::strerror(errno));
        sent += static_cast<std::size_t>(result);
    }
}

void recv_all(int fd, std::uint8_t* bytes, std::size_t size) {
    std::size_t received = 0;
    while (received < size) {
        const auto result = ::recv(fd, bytes + received, size - received, 0);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) throw std::runtime_error("MQTT connection closed while receiving");
        received += static_cast<std::size_t>(result);
    }
}

std::vector<std::uint8_t> packet(std::uint8_t header, const std::vector<std::uint8_t>& body) {
    auto result = std::vector<std::uint8_t>{header};
    const auto length = mqtt_encode_remaining_length(body.size());
    result.insert(result.end(), length.begin(), length.end());
    result.insert(result.end(), body.begin(), body.end());
    return result;
}

}  // namespace

std::vector<std::uint8_t> mqtt_encode_remaining_length(std::size_t length) {
    if (length > 268435455U) throw std::invalid_argument("MQTT packet is too large");
    std::vector<std::uint8_t> result;
    do {
        auto byte = static_cast<std::uint8_t>(length % 128U);
        length /= 128U;
        if (length != 0) byte |= 0x80U;
        result.push_back(byte);
    } while (length != 0);
    return result;
}

struct MqttPublisher::Impl {
    explicit Impl(MqttConfig value) : config(std::move(value)) {}
    MqttConfig config;
    int fd = -1;
    std::uint16_t packet_id = 0;
};

MqttPublisher::MqttPublisher(MqttConfig config) : impl_(std::make_unique<Impl>(std::move(config))) {}
MqttPublisher::~MqttPublisher() { disconnect(); }

void MqttPublisher::connect() {
    disconnect();
    if (impl_->config.qos < 0 || impl_->config.qos > 1) throw std::invalid_argument("MQTT QoS must be 0 or 1");
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    addrinfo* addresses = nullptr;
    const auto port = std::to_string(impl_->config.port);
    const int lookup = ::getaddrinfo(impl_->config.host.c_str(), port.c_str(), &hints, &addresses);
    if (lookup != 0) throw std::runtime_error(std::string("MQTT DNS lookup failed: ") + gai_strerror(lookup));
    for (auto* address = addresses; address != nullptr; address = address->ai_next) {
        const int fd = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (fd < 0) continue;
        if (::connect(fd, address->ai_addr, address->ai_addrlen) == 0) {
            impl_->fd = fd;
            break;
        }
        (void)::close(fd);
    }
    ::freeaddrinfo(addresses);
    if (impl_->fd < 0) throw std::runtime_error("MQTT broker connection failed");

    std::vector<std::uint8_t> body;
    append_string(body, "MQTT");
    body.push_back(4);
    std::uint8_t flags = 0x02;
    if (!impl_->config.username.empty()) flags |= 0x80;
    if (!impl_->config.password.empty()) flags |= 0x40;
    body.push_back(flags);
    append_u16(body, impl_->config.keepalive_seconds);
    append_string(body, impl_->config.client_id);
    if (!impl_->config.username.empty()) append_string(body, impl_->config.username);
    if (!impl_->config.password.empty()) append_string(body, impl_->config.password);
    send_all(impl_->fd, packet(0x10, body));
    std::uint8_t response[4]{};
    recv_all(impl_->fd, response, sizeof(response));
    if (response[0] != 0x20 || response[1] != 0x02 || response[3] != 0) {
        disconnect();
        throw std::runtime_error("MQTT CONNACK rejected with code " + std::to_string(response[3]));
    }
}

void MqttPublisher::disconnect() noexcept {
    if (impl_ && impl_->fd >= 0) {
        const std::vector<std::uint8_t> packet_bytes = {0xe0, 0x00};
        (void)::send(impl_->fd, packet_bytes.data(), packet_bytes.size(), MSG_NOSIGNAL);
        (void)::close(impl_->fd);
        impl_->fd = -1;
    }
}

bool MqttPublisher::is_connected() const noexcept { return impl_->fd >= 0; }

void MqttPublisher::publish(const std::string& topic, const std::string& payload) {
    if (!is_connected()) throw std::runtime_error("MQTT publisher is not connected");
    std::vector<std::uint8_t> body;
    append_string(body, topic);
    std::uint16_t id = 0;
    if (impl_->config.qos == 1) {
        id = ++impl_->packet_id;
        if (id == 0) id = ++impl_->packet_id;
        append_u16(body, id);
    }
    body.insert(body.end(), payload.begin(), payload.end());
    const std::uint8_t header = static_cast<std::uint8_t>(0x30U |
        (impl_->config.qos << 1U) | (impl_->config.retain ? 1U : 0U));
    send_all(impl_->fd, packet(header, body));
    if (impl_->config.qos == 1) {
        std::uint8_t response[4]{};
        recv_all(impl_->fd, response, sizeof(response));
        if (response[0] != 0x40 || response[1] != 0x02 ||
            (static_cast<std::uint16_t>(response[2]) << 8U | response[3]) != id) {
            throw std::runtime_error("MQTT PUBACK mismatch");
        }
    }
}

}  // namespace smart_cat
