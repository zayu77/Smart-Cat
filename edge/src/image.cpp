#include "smart_cat/image.hpp"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <cstring>
#include <stdexcept>

namespace smart_cat {
namespace {

std::string read_token(std::istream& input) {
    std::string token;
    while (input >> token) {
        if (!token.empty() && token.front() == '#') {
            std::string ignored;
            std::getline(input, ignored);
            continue;
        }
        return token;
    }
    throw std::runtime_error("unexpected end of PPM file");
}

std::uint32_t parse_positive(const std::string& token, const char* name) {
    std::size_t consumed = 0;
    const auto value = std::stoul(token, &consumed);
    if (consumed != token.size() || value == 0 || value > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error(std::string("invalid PPM ") + name);
    }
    return static_cast<std::uint32_t>(value);
}

}  // namespace

RgbImage load_ppm(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open PPM image: " + path);
    const auto magic = read_token(input);
    if (magic != "P6") throw std::runtime_error("only binary P6 PPM is supported: " + path);
    const auto width = parse_positive(read_token(input), "width");
    const auto height = parse_positive(read_token(input), "height");
    const auto maximum = parse_positive(read_token(input), "maximum value");
    if (maximum != 255) throw std::runtime_error("PPM maximum value must be 255");
    input.get();
    RgbImage image{width, height, {}};
    image.data.resize(static_cast<std::size_t>(width) * height * 3U);
    input.read(reinterpret_cast<char*>(image.data.data()), static_cast<std::streamsize>(image.data.size()));
    if (input.gcount() != static_cast<std::streamsize>(image.data.size())) {
        throw std::runtime_error("PPM pixel data is truncated: " + path);
    }
    return image;
}

RgbImage load_image(const std::string& path) {
    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* decoded = stbi_load(path.c_str(), &width, &height, &channels, 3);
    if (decoded == nullptr || width <= 0 || height <= 0) {
        const std::string reason = stbi_failure_reason() == nullptr ? "unknown decoder error" : stbi_failure_reason();
        if (decoded != nullptr) stbi_image_free(decoded);
        throw std::runtime_error("cannot decode image " + path + ": " + reason);
    }
    RgbImage image;
    image.width = static_cast<std::uint32_t>(width);
    image.height = static_cast<std::uint32_t>(height);
    image.data.assign(decoded, decoded + static_cast<std::size_t>(width) * height * 3U);
    stbi_image_free(decoded);
    return image;
}

RgbImage load_image_memory(const std::uint8_t* bytes, std::size_t size,
                           const std::string& description) {
    if (bytes == nullptr || size == 0) {
        throw std::invalid_argument("encoded image buffer is empty: " + description);
    }
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("encoded image buffer is too large: " + description);
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* decoded = stbi_load_from_memory(bytes, static_cast<int>(size),
                                             &width, &height, &channels, 3);
    if (decoded == nullptr || width <= 0 || height <= 0) {
        const std::string reason = stbi_failure_reason() == nullptr ? "unknown decoder error" : stbi_failure_reason();
        if (decoded != nullptr) stbi_image_free(decoded);
        throw std::runtime_error("cannot decode image " + description + ": " + reason);
    }
    RgbImage image;
    image.width = static_cast<std::uint32_t>(width);
    image.height = static_cast<std::uint32_t>(height);
    image.data.assign(decoded, decoded + static_cast<std::size_t>(width) * height * 3U);
    stbi_image_free(decoded);
    return image;
}

RgbImage yuyv_to_rgb(const std::uint8_t* bytes, std::size_t size,
                    std::uint32_t width, std::uint32_t height) {
    if (bytes == nullptr || width == 0 || height == 0) {
        throw std::invalid_argument("invalid YUYV frame dimensions");
    }
    if ((width & 1U) != 0) throw std::invalid_argument("YUYV width must be even");
    const auto required = static_cast<std::size_t>(width) * height * 2U;
    if (size < required) throw std::invalid_argument("YUYV frame is truncated");
    RgbImage image{width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 3U)};
    const auto clamp_channel = [](int value) -> std::uint8_t {
        return static_cast<std::uint8_t>(std::clamp(value, 0, 255));
    };
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; x += 2) {
            const auto source = (static_cast<std::size_t>(y) * width + x) * 2U;
            const int y0 = bytes[source];
            const int u = bytes[source + 1] - 128;
            const int y1 = bytes[source + 2];
            const int v = bytes[source + 3] - 128;
            const auto write_pixel = [&](std::uint32_t pixel, int luminance) {
                const int c = luminance - 16;
                const int r = (298 * c + 409 * v + 128) >> 8;
                const int g = (298 * c - 100 * u - 208 * v + 128) >> 8;
                const int b = (298 * c + 516 * u + 128) >> 8;
                const auto destination = (static_cast<std::size_t>(y) * width + pixel) * 3U;
                image.data[destination] = clamp_channel(r);
                image.data[destination + 1] = clamp_channel(g);
                image.data[destination + 2] = clamp_channel(b);
            };
            write_pixel(x, y0);
            if (x + 1 < width) write_pixel(x + 1, y1);
        }
    }
    return image;
}

RgbImage resize_rgb(const RgbImage& source, std::uint32_t width, std::uint32_t height) {
    if (source.width == 0 || source.height == 0 || source.data.size() !=
        static_cast<std::size_t>(source.width) * source.height * 3U) {
        throw std::invalid_argument("invalid RGB image");
    }
    if (width == 0 || height == 0) throw std::invalid_argument("resize dimensions must be positive");
    RgbImage result{width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 3U)};
    for (std::uint32_t y = 0; y < height; ++y) {
        const float source_y = (static_cast<float>(y) + 0.5F) * source.height / height - 0.5F;
        const auto y0 = static_cast<std::int32_t>(std::floor(std::max(0.0F, source_y)));
        const auto y1 = std::min<std::int32_t>(y0 + 1, static_cast<std::int32_t>(source.height - 1));
        const float fy = std::clamp(source_y - static_cast<float>(y0), 0.0F, 1.0F);
        for (std::uint32_t x = 0; x < width; ++x) {
            const float source_x = (static_cast<float>(x) + 0.5F) * source.width / width - 0.5F;
            const auto x0 = static_cast<std::int32_t>(std::floor(std::max(0.0F, source_x)));
            const auto x1 = std::min<std::int32_t>(x0 + 1, static_cast<std::int32_t>(source.width - 1));
            const float fx = std::clamp(source_x - static_cast<float>(x0), 0.0F, 1.0F);
            const auto destination = (static_cast<std::size_t>(y) * width + x) * 3U;
            const auto top = (static_cast<std::size_t>(y0) * source.width + x0) * 3U;
            const auto top_right = (static_cast<std::size_t>(y0) * source.width + x1) * 3U;
            const auto bottom = (static_cast<std::size_t>(y1) * source.width + x0) * 3U;
            const auto bottom_right = (static_cast<std::size_t>(y1) * source.width + x1) * 3U;
            for (std::size_t channel = 0; channel < 3; ++channel) {
                const float top_value = source.data[top + channel] * (1.0F - fx) + source.data[top_right + channel] * fx;
                const float bottom_value = source.data[bottom + channel] * (1.0F - fx) + source.data[bottom_right + channel] * fx;
                result.data[destination + channel] = static_cast<std::uint8_t>(std::lround(top_value * (1.0F - fy) + bottom_value * fy));
            }
        }
    }
    return result;
}

PreprocessedImage preprocess_rgb(const RgbImage& source, const PreprocessConfig& config) {
    if (config.size == 0) throw std::invalid_argument("preprocess size must be positive");
    if (config.type != TensorType::UINT8 && config.type != TensorType::FLOAT32) {
        throw std::invalid_argument("preprocessing currently supports UINT8 and FLOAT32 source tensors");
    }
    if (config.type == TensorType::FLOAT32 && !config.normalize_0_1) {
        throw std::invalid_argument("FLOAT32 preprocessing requires normalize_0_1");
    }
    const auto resized = resize_rgb(source, config.size, config.size);
    const auto element_count = static_cast<std::size_t>(config.size) * config.size * 3U;
    PreprocessedImage result;
    result.width = config.size;
    result.height = config.size;
    result.layout = config.layout;
    result.type = config.type;
    result.bytes.resize(element_count * (config.type == TensorType::FLOAT32 ? sizeof(float) : sizeof(std::uint8_t)));
    auto write_pixel = [&](std::uint32_t y, std::uint32_t x, std::size_t channel, std::uint8_t value) {
        const auto source_index = (static_cast<std::size_t>(y) * config.size + x) * 3U + channel;
        const auto output_index = config.layout == TensorLayout::NHWC ? source_index
            : channel * static_cast<std::size_t>(config.size) * config.size + static_cast<std::size_t>(y) * config.size + x;
        if (config.type == TensorType::FLOAT32) {
            const float normalized = static_cast<float>(value) / 255.0F;
            std::memcpy(result.bytes.data() + output_index * sizeof(float), &normalized, sizeof(normalized));
        } else result.bytes[output_index] = value;
    };
    for (std::uint32_t y = 0; y < config.size; ++y)
        for (std::uint32_t x = 0; x < config.size; ++x)
            for (std::size_t channel = 0; channel < 3; ++channel)
                write_pixel(y, x, channel, resized.data[(static_cast<std::size_t>(y) * config.size + x) * 3U + channel]);
    return result;
}

}  // namespace smart_cat
