#include "smart_cat/hx711.hpp"

#include <gpiod.h>

#include <chrono>
#include <stdexcept>
#include <thread>
#include <utility>

namespace smart_cat {
namespace {

class GpiodLine {
public:
    GpiodLine(const std::string& chip_name, std::uint32_t offset, bool output) {
        chip_ = gpiod_chip_open_by_name(chip_name.c_str());
        if (chip_ == nullptr) {
            throw std::runtime_error("cannot open GPIO chip: " + chip_name);
        }
        line_ = gpiod_chip_get_line(chip_, offset);
        if (line_ == nullptr) {
            gpiod_chip_close(chip_);
            chip_ = nullptr;
            throw std::runtime_error("cannot get GPIO line " + std::to_string(offset) + " from " + chip_name);
        }
        const int result = output
            ? gpiod_line_request_output(line_, "smart-cat-hx711", 0)
            : gpiod_line_request_input(line_, "smart-cat-hx711");
        if (result < 0) {
            gpiod_chip_close(chip_);
            chip_ = nullptr;
            throw std::runtime_error("cannot request GPIO line " + std::to_string(offset));
        }
    }

    ~GpiodLine() {
        if (line_ != nullptr) gpiod_line_release(line_);
        if (chip_ != nullptr) gpiod_chip_close(chip_);
    }

    int read() const {
        const int value = gpiod_line_get_value(line_);
        if (value < 0) throw std::runtime_error("cannot read HX711 GPIO line");
        return value;
    }

    void write(int value) const {
        if (gpiod_line_set_value(line_, value ? 1 : 0) < 0) {
            throw std::runtime_error("cannot write HX711 GPIO line");
        }
    }

private:
    gpiod_chip* chip_ = nullptr;
    gpiod_line* line_ = nullptr;
};

}  // namespace

struct Hx711::Impl {
    explicit Impl(Hx711Config value) : config(std::move(value)) {}
    Hx711Config config;
    std::unique_ptr<GpiodLine> dout;
    std::unique_ptr<GpiodLine> sck;
    bool open = false;
};

Hx711::Hx711(Hx711Config config) : impl_(std::make_unique<Impl>(std::move(config))) {}
Hx711::~Hx711() { close(); }

void Hx711::open() {
    close();
    impl_->dout = std::make_unique<GpiodLine>(impl_->config.dout_chip, impl_->config.dout_line, false);
    try {
        impl_->sck = std::make_unique<GpiodLine>(impl_->config.sck_chip, impl_->config.sck_line, true);
        impl_->sck->write(0);
        impl_->open = true;
    } catch (...) {
        impl_->dout.reset();
        throw;
    }
}

void Hx711::close() noexcept {
    impl_->open = false;
    impl_->sck.reset();
    impl_->dout.reset();
}

bool Hx711::is_open() const noexcept { return impl_->open; }
const Hx711Config& Hx711::config() const noexcept { return impl_->config; }

bool Hx711::wait_ready() {
    if (!is_open()) throw std::runtime_error("HX711 is not open");
    const auto deadline = std::chrono::steady_clock::now() + impl_->config.ready_timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (impl_->dout->read() == 0) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

std::int32_t Hx711::read_raw_once() {
    if (!wait_ready()) throw std::runtime_error("HX711 not ready before timeout");
    std::uint32_t value = 0;
    for (int bit = 0; bit < 24; ++bit) {
        impl_->sck->write(1);
        value = (value << 1U) | static_cast<std::uint32_t>(impl_->dout->read());
        impl_->sck->write(0);
    }
    impl_->sck->write(1);
    impl_->sck->write(0);
    return decode_hx711_value(value);
}

std::vector<std::int32_t> Hx711::read_values(std::size_t samples) {
    if (samples == 0) throw std::invalid_argument("HX711 sample count must be positive");
    if (!is_open()) throw std::runtime_error("HX711 is not open");
    std::vector<std::int32_t> values;
    values.reserve(samples);
    for (std::size_t index = 0; index < samples; ++index) {
        values.push_back(read_raw_once());
        if (index + 1 < samples) std::this_thread::sleep_for(impl_->config.sample_interval);
    }
    return values;
}

}  // namespace smart_cat
