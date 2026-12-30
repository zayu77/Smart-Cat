#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace smart_cat {

struct Hx711Config {
    std::string dout_chip = "gpiochip4";
    std::uint32_t dout_line = 6;
    std::string sck_chip = "gpiochip4";
    std::uint32_t sck_line = 4;
    double offset = 0.0;
    double scale = 1.0;
    std::chrono::milliseconds ready_timeout{1000};
    std::chrono::milliseconds sample_interval{50};
};

std::int32_t decode_hx711_value(std::uint32_t value);
double filter_hx711_raw(const std::vector<std::int32_t>& values, double max_deviation = 5000.0);
double hx711_grams_from_raw(double raw, const Hx711Config& config);

class Hx711 {
public:
    explicit Hx711(Hx711Config config);
    ~Hx711();

    Hx711(const Hx711&) = delete;
    Hx711& operator=(const Hx711&) = delete;

    void open();
    void close() noexcept;
    bool is_open() const noexcept;
    const Hx711Config& config() const noexcept;
    bool wait_ready();
    std::int32_t read_raw_once();
    std::vector<std::int32_t> read_values(std::size_t samples);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace smart_cat
