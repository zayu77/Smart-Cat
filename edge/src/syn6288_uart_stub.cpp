#include "smart_cat/syn6288.hpp"

#include <stdexcept>
#include <utility>

namespace smart_cat {

struct Syn6288Uart::Impl {
    explicit Impl(Syn6288Config value) : config(std::move(value)) {}
    Syn6288Config config;
    bool open = false;
};

Syn6288Uart::Syn6288Uart(Syn6288Config config) : impl_(std::make_unique<Impl>(std::move(config))) {}
Syn6288Uart::~Syn6288Uart() = default;
void Syn6288Uart::open() {
    throw std::runtime_error("SYN6288 termios backend is available only on Linux");
}
void Syn6288Uart::close() noexcept { impl_->open = false; }
bool Syn6288Uart::is_open() const noexcept { return impl_->open; }
const Syn6288Config& Syn6288Uart::config() const noexcept { return impl_->config; }
std::vector<std::uint8_t> Syn6288Uart::speak(const std::string&, bool, int) {
    throw std::runtime_error("SYN6288 termios backend is available only on Linux");
}

}  // namespace smart_cat
