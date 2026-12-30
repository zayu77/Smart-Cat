#include "smart_cat/yolo_postprocess.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace smart_cat {
namespace {

float sigmoid(float value) {
    return 1.0F / (1.0F + std::exp(-value));
}

float iou(const Detection& left, const Detection& right) {
    const float x1 = std::max(left.x1, right.x1);
    const float y1 = std::max(left.y1, right.y1);
    const float x2 = std::min(left.x2, right.x2);
    const float y2 = std::min(left.y2, right.y2);
    const float intersection = std::max(0.0F, x2 - x1) * std::max(0.0F, y2 - y1);
    const float left_area = std::max(0.0F, left.x2 - left.x1) * std::max(0.0F, left.y2 - left.y1);
    const float right_area = std::max(0.0F, right.x2 - right.x1) * std::max(0.0F, right.y2 - right.y1);
    return intersection / std::max(left_area + right_area - intersection, 1.0e-6F);
}

}  // namespace

std::vector<Detection> decode_yolo_output(
    const float* values, std::size_t value_count, const YoloDecodeConfig& config) {
    const auto class_count = config.labels.size();
    const auto row_width = 4U + class_count;
    const auto row_width_with_objectness = 5U + class_count;
    if (values == nullptr || class_count == 0 || config.original_width == 0 || config.original_height == 0 ||
        config.input_size == 0 || config.max_detections == 0) {
        throw std::invalid_argument("invalid YOLO decode configuration");
    }
    if (value_count == 0) throw std::invalid_argument("YOLO output is empty");
    bool channels_first = false;
    std::size_t row_count = 0;
    std::size_t row_size = 0;
    if (config.output_dimensions.size() >= 2) {
        const auto first = config.output_dimensions[config.output_dimensions.size() - 2];
        const auto second = config.output_dimensions.back();
        const bool first_is_width = first == row_width || first == row_width_with_objectness;
        const bool second_is_width = second == row_width || second == row_width_with_objectness;
        if (first_is_width && !second_is_width) {
            channels_first = true;
            row_size = first;
            row_count = second;
        } else if (second_is_width && !first_is_width) {
            row_size = second;
            row_count = first;
        }
    }
    if (row_count == 0) {
        if (value_count % row_width == 0) row_size = row_width;
        else if (value_count % row_width_with_objectness == 0) row_size = row_width_with_objectness;
        else throw std::invalid_argument("YOLO output size does not match label count");
        row_count = value_count / row_size;
    }
    if (row_count * row_size != value_count) throw std::invalid_argument("YOLO output shape and size disagree");
    const bool has_objectness = row_size == row_width_with_objectness;
    std::vector<Detection> candidates;
    candidates.reserve(row_count);

    for (std::size_t row = 0; row < row_count; ++row) {
        const auto value_at = [&](std::size_t column) -> float {
            return channels_first ? values[column * row_count + row] : values[row * row_size + column];
        };
        std::vector<float> scores(class_count);
        float objectness = 1.0F;
        if (has_objectness) {
            objectness = config.score_sigmoid ? sigmoid(value_at(4)) : value_at(4);
        }
        int best_class = 0;
        for (std::size_t class_id = 0; class_id < class_count; ++class_id) {
            scores[class_id] = config.score_sigmoid ? sigmoid(value_at(4 + (has_objectness ? 1 : 0) + class_id))
                                                    : value_at(4 + (has_objectness ? 1 : 0) + class_id);
            scores[class_id] *= objectness;
            if (scores[class_id] > scores[best_class]) best_class = static_cast<int>(class_id);
        }
        const float confidence = scores[best_class];
        if (!std::isfinite(confidence) || confidence < config.confidence_threshold) continue;

        const float max_box = std::max(value_at(0), std::max(value_at(1), std::max(value_at(2), value_at(3))));
        const float scale_x = max_box <= 2.0F
            ? static_cast<float>(config.original_width)
            : static_cast<float>(config.original_width) / config.input_size;
        const float scale_y = max_box <= 2.0F
            ? static_cast<float>(config.original_height)
            : static_cast<float>(config.original_height) / config.input_size;
        const float cx = value_at(0) * scale_x;
        const float cy = value_at(1) * scale_y;
        const float width = value_at(2) * scale_x;
        const float height = value_at(3) * scale_y;
        Detection detection;
        detection.product_id = config.labels[static_cast<std::size_t>(best_class)];
        detection.class_id = best_class;
        detection.confidence = confidence;
        detection.x1 = std::clamp(cx - width / 2.0F, 0.0F, static_cast<float>(config.original_width - 1));
        detection.y1 = std::clamp(cy - height / 2.0F, 0.0F, static_cast<float>(config.original_height - 1));
        detection.x2 = std::clamp(cx + width / 2.0F, 0.0F, static_cast<float>(config.original_width - 1));
        detection.y2 = std::clamp(cy + height / 2.0F, 0.0F, static_cast<float>(config.original_height - 1));
        candidates.push_back(std::move(detection));
    }

    std::sort(candidates.begin(), candidates.end(), [](const Detection& left, const Detection& right) {
        return left.confidence > right.confidence;
    });
    std::vector<Detection> result;
    for (const auto& candidate : candidates) {
        bool suppressed = false;
        for (const auto& kept : result) {
            if (candidate.class_id == kept.class_id && iou(candidate, kept) > config.iou_threshold) {
                suppressed = true;
                break;
            }
        }
        if (!suppressed) {
            result.push_back(candidate);
            if (result.size() == config.max_detections) break;
        }
    }
    return result;
}

}  // namespace smart_cat
