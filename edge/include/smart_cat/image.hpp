#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace smart_cat {

struct RgbImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> data;
};

enum class TensorLayout { NHWC, NCHW };
enum class TensorType { UINT8, FLOAT32, FLOAT16, INT8, UINT16, INT16, INT32, UNKNOWN };

struct PreprocessConfig {
    std::uint32_t size = 640;
    TensorLayout layout = TensorLayout::NHWC;
    TensorType type = TensorType::UINT8;
    bool normalize_0_1 = false;
};

struct PreprocessedImage {
    std::vector<std::uint8_t> bytes;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    TensorLayout layout = TensorLayout::NHWC;
    TensorType type = TensorType::UINT8;
};

RgbImage load_ppm(const std::string& path);
RgbImage load_image(const std::string& path);
RgbImage load_image_memory(const std::uint8_t* bytes, std::size_t size,
                           const std::string& description = "memory image");
RgbImage yuyv_to_rgb(const std::uint8_t* bytes, std::size_t size,
                    std::uint32_t width, std::uint32_t height);
RgbImage resize_rgb(const RgbImage& source, std::uint32_t width, std::uint32_t height);
PreprocessedImage preprocess_rgb(const RgbImage& source, const PreprocessConfig& config);

}  // namespace smart_cat
