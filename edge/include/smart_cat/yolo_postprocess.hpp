#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace smart_cat {

struct Detection {
    std::string product_id;
    std::int32_t class_id = -1;
    float confidence = 0.0F;
    float x1 = 0.0F;
    float y1 = 0.0F;
    float x2 = 0.0F;
    float y2 = 0.0F;
};

struct YoloDecodeConfig {
    std::vector<std::string> labels;
    std::uint32_t input_size = 640;
    std::uint32_t original_width = 0;
    std::uint32_t original_height = 0;
    float confidence_threshold = 0.25F;
    float iou_threshold = 0.45F;
    std::size_t max_detections = 20;
    bool score_sigmoid = false;
    std::vector<std::uint32_t> output_dimensions;
};

std::vector<Detection> decode_yolo_output(
    const float* values, std::size_t value_count, const YoloDecodeConfig& config);

}  // namespace smart_cat
