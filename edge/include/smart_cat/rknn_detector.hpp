#pragma once

#include "smart_cat/image.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace smart_cat {

struct RknnTensorInfo {
    std::uint32_t index = 0;
    std::vector<std::uint32_t> dimensions;
    TensorType type = TensorType::FLOAT32;
    TensorLayout layout = TensorLayout::NHWC;
    std::uint32_t byte_size = 0;
};

struct RknnOutput {
    std::vector<float> values;
    std::vector<std::uint32_t> dimensions;
};

class RknnDetector {
public:
    RknnDetector(std::string model_path, std::vector<std::string> labels);
    ~RknnDetector();

    RknnDetector(const RknnDetector&) = delete;
    RknnDetector& operator=(const RknnDetector&) = delete;

    const RknnTensorInfo& input_info() const noexcept;
    const std::vector<RknnTensorInfo>& output_info() const noexcept;
    std::vector<RknnOutput> infer(const PreprocessedImage& input);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace smart_cat
