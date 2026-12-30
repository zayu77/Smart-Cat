#include "smart_cat/rknn_detector.hpp"

#include <stdexcept>

namespace smart_cat {

struct RknnDetector::Impl {
    RknnTensorInfo input;
    std::vector<RknnTensorInfo> outputs;
};

RknnDetector::RknnDetector(std::string, std::vector<std::string>)
    : impl_(std::make_unique<Impl>()) {
    throw std::runtime_error(
        "RKNN C API is disabled in this build. Configure SMART_CAT_ENABLE_RKNN with the RKNN SDK.");
}

RknnDetector::~RknnDetector() = default;

const RknnTensorInfo& RknnDetector::input_info() const noexcept { return impl_->input; }
const std::vector<RknnTensorInfo>& RknnDetector::output_info() const noexcept { return impl_->outputs; }

std::vector<RknnOutput> RknnDetector::infer(const PreprocessedImage&) {
    throw std::runtime_error("RKNN C API is disabled in this build");
}

}  // namespace smart_cat
