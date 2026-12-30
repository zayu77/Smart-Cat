#include "smart_cat/hx711.hpp"

#include <stdexcept>
#include <utility>

namespace smart_cat {

struct Hx711::Impl {
    explicit Impl(Hx711Config value) : config(std::move(value)) {}
    Hx711Config config;
    bool open = false;
};

Hx711::Hx711(Hx711Config config) : impl_(std::make_unique<Impl>(std::move(config))) {}
Hx711::~Hx711() = default;

void Hx711::open() {
    throw std::runtime_error("HX711 GPIO backend is unavailable in this build. Enable SMART_CAT_ENABLE_GPIOD on Linux.");
}
void Hx711::close() noexcept { impl_->open = false; }
bool Hx711::is_open() const noexcept { return impl_->open; }
const Hx711Config& Hx711::config() const noexcept { return impl_->config; }
bool Hx711::wait_ready() { throw std::runtime_error("HX711 GPIO backend is unavailable in this build"); }
std::int32_t Hx711::read_raw_once() { throw std::runtime_error("HX711 GPIO backend is unavailable in this build"); }
std::vector<std::int32_t> Hx711::read_values(std::size_t) {
    throw std::runtime_error("HX711 GPIO backend is unavailable in this build");
}

}  // namespace smart_cat
