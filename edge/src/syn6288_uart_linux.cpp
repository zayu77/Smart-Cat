#include "smart_cat/syn6288.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <stdexcept>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace smart_cat {
namespace {

speed_t baud_constant(int baudrate) {
    switch (baudrate) {
    case 1200: return B1200;
    case 2400: return B2400;
    case 4800: return B4800;
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    case 230400: return B230400;
    default: throw std::invalid_argument("unsupported SYN6288 baudrate");
    }
}

std::runtime_error uart_error(const char* operation) {
    return std::runtime_error(std::string(operation) + ": " + std::strerror(errno));
}

}  // namespace

struct Syn6288Uart::Impl {
    explicit Impl(Syn6288Config value) : config(std::move(value)) {}
    Syn6288Config config;
    int fd = -1;
};

Syn6288Uart::Syn6288Uart(Syn6288Config config) : impl_(std::make_unique<Impl>(std::move(config))) {}
Syn6288Uart::~Syn6288Uart() { close(); }

void Syn6288Uart::open() {
    close();
    const auto speed = baud_constant(impl_->config.baudrate);
    impl_->fd = ::open(impl_->config.port.c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (impl_->fd < 0) throw uart_error("open SYN6288 UART");
    termios settings{};
    if (::tcgetattr(impl_->fd, &settings) < 0) {
        close();
        throw uart_error("tcgetattr SYN6288 UART");
    }
    ::cfmakeraw(&settings);
    ::cfsetispeed(&settings, speed);
    ::cfsetospeed(&settings, speed);
    settings.c_cflag |= CLOCAL | CREAD;
    settings.c_cflag &= ~CSTOPB;
    settings.c_cflag &= ~PARENB;
    settings.c_cflag &= ~CSIZE;
    settings.c_cflag |= CS8;
    settings.c_cc[VMIN] = 0;
    settings.c_cc[VTIME] = static_cast<cc_t>(std::clamp(impl_->config.timeout_ms / 100, 0, 255));
    if (::tcsetattr(impl_->fd, TCSANOW, &settings) < 0) {
        close();
        throw uart_error("tcsetattr SYN6288 UART");
    }
    if (::tcflush(impl_->fd, TCIOFLUSH) < 0) {
        close();
        throw uart_error("tcflush SYN6288 UART");
    }
}

void Syn6288Uart::close() noexcept {
    if (impl_ && impl_->fd >= 0) (void)::close(impl_->fd);
    if (impl_) impl_->fd = -1;
}

bool Syn6288Uart::is_open() const noexcept { return impl_->fd >= 0; }
const Syn6288Config& Syn6288Uart::config() const noexcept { return impl_->config; }

std::vector<std::uint8_t> Syn6288Uart::speak(const std::string& text, bool read_response,
                                             int response_wait_ms) {
    if (!is_open()) throw std::runtime_error("SYN6288 UART is not open");
    if (response_wait_ms < 0) throw std::invalid_argument("response wait must be non-negative");
    const auto frame = build_syn6288_frame(text, impl_->config);
    std::size_t written = 0;
    while (written < frame.size()) {
        const auto result = ::write(impl_->fd, frame.data() + written, frame.size() - written);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) throw uart_error("write SYN6288 frame");
        written += static_cast<std::size_t>(result);
    }
    if (::tcdrain(impl_->fd) < 0) throw uart_error("tcdrain SYN6288 UART");
    if (!read_response) return {};
    std::this_thread::sleep_for(std::chrono::milliseconds(response_wait_ms));
    std::vector<std::uint8_t> response;
    pollfd descriptor{impl_->fd, POLLIN, 0};
    while (::poll(&descriptor, 1, 0) > 0 && (descriptor.revents & POLLIN)) {
        std::uint8_t buffer[256];
        const auto result = ::read(impl_->fd, buffer, sizeof(buffer));
        if (result <= 0) break;
        response.insert(response.end(), buffer, buffer + result);
    }
    return response;
}

}  // namespace smart_cat
