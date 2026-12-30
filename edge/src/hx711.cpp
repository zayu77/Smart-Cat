#include "smart_cat/hx711.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace smart_cat {

std::int32_t decode_hx711_value(std::uint32_t value) {
    value &= 0x00ffffffU;
    if ((value & 0x00800000U) != 0) value |= 0xff000000U;
    return static_cast<std::int32_t>(value);
}

double filter_hx711_raw(const std::vector<std::int32_t>& values, double max_deviation) {
    if (values.empty()) throw std::invalid_argument("HX711 sample list is empty");
    if (!std::isfinite(max_deviation) || max_deviation < 0.0) {
        throw std::invalid_argument("HX711 max deviation must be finite and non-negative");
    }
    std::vector<std::int32_t> sorted = values;
    std::sort(sorted.begin(), sorted.end());
    const auto middle = sorted.size() / 2;
    const double median = sorted.size() % 2 == 0
        ? (static_cast<double>(sorted[middle - 1]) + sorted[middle]) / 2.0
        : sorted[middle];
    std::vector<std::int32_t> filtered;
    for (const auto value : values) {
        if (std::abs(static_cast<double>(value) - median) <= max_deviation) filtered.push_back(value);
    }
    if (filtered.empty()) filtered = values;
    std::sort(filtered.begin(), filtered.end());
    const auto filtered_middle = filtered.size() / 2;
    return filtered.size() % 2 == 0
        ? (static_cast<double>(filtered[filtered_middle - 1]) + filtered[filtered_middle]) / 2.0
        : filtered[filtered_middle];
}

double hx711_grams_from_raw(double raw, const Hx711Config& config) {
    if (!std::isfinite(raw) || !std::isfinite(config.offset) || !std::isfinite(config.scale) ||
        std::abs(config.scale) < 1.0e-12) {
        throw std::invalid_argument("HX711 scale must be finite and non-zero");
    }
    return (raw - config.offset) / config.scale;
}

}  // namespace smart_cat
