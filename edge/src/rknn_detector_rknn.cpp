#include "smart_cat/rknn_detector.hpp"

#include <rknn_api.h>

#include <cstring>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace smart_cat {
namespace {

TensorType tensor_type(rknn_tensor_type value) {
    if (value == RKNN_TENSOR_UINT8) return TensorType::UINT8;
    if (value == RKNN_TENSOR_FLOAT32) return TensorType::FLOAT32;
    if (value == RKNN_TENSOR_FLOAT16) return TensorType::FLOAT16;
    if (value == RKNN_TENSOR_INT8) return TensorType::INT8;
    if (value == RKNN_TENSOR_UINT16) return TensorType::UINT16;
    if (value == RKNN_TENSOR_INT16) return TensorType::INT16;
    if (value == RKNN_TENSOR_INT32) return TensorType::INT32;
    return TensorType::UNKNOWN;
}

TensorLayout tensor_layout(rknn_tensor_format value) {
    if (value == RKNN_TENSOR_NHWC) return TensorLayout::NHWC;
    if (value == RKNN_TENSOR_NCHW) return TensorLayout::NCHW;
    throw std::runtime_error("RKNN model input format must be NHWC or NCHW");
}

rknn_tensor_type native_type(TensorType value) {
    switch (value) {
    case TensorType::UINT8: return RKNN_TENSOR_UINT8;
    case TensorType::FLOAT32: return RKNN_TENSOR_FLOAT32;
    case TensorType::FLOAT16: return RKNN_TENSOR_FLOAT16;
    case TensorType::INT8: return RKNN_TENSOR_INT8;
    case TensorType::UINT16: return RKNN_TENSOR_UINT16;
    case TensorType::INT16: return RKNN_TENSOR_INT16;
    case TensorType::INT32: return RKNN_TENSOR_INT32;
    default: throw std::invalid_argument("unsupported RKNN input source type");
    }
}

rknn_tensor_format native_layout(TensorLayout value) {
    return value == TensorLayout::NHWC ? RKNN_TENSOR_NHWC : RKNN_TENSOR_NCHW;
}

RknnTensorInfo read_info(rknn_context context, std::uint32_t index, bool input) {
    rknn_tensor_attr attr{};
    attr.index = index;
    const auto command = input ? RKNN_QUERY_INPUT_ATTR : RKNN_QUERY_OUTPUT_ATTR;
    const auto status = rknn_query(context, command, &attr, sizeof(attr));
    if (status != RKNN_SUCC) throw std::runtime_error("rknn_query tensor attribute failed: " + std::to_string(status));
    RknnTensorInfo result;
    result.index = index;
    result.type = input ? tensor_type(attr.type) : TensorType::FLOAT32;
    result.layout = input ? tensor_layout(attr.fmt) :
        (attr.fmt == RKNN_TENSOR_NCHW ? TensorLayout::NCHW : TensorLayout::NHWC);
    result.byte_size = attr.size;
    result.dimensions.assign(attr.dims, attr.dims + attr.n_dims);
    return result;
}

}  // namespace

struct RknnDetector::Impl {
    rknn_context context = 0;
    std::vector<std::uint8_t> model;
    RknnTensorInfo input;
    std::vector<RknnTensorInfo> outputs;

    ~Impl() {
        if (context != 0) rknn_destroy(context);
    }
};

RknnDetector::RknnDetector(std::string model_path, std::vector<std::string>)
    : impl_(std::make_unique<Impl>()) {
    std::ifstream file(model_path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("cannot open RKNN model: " + model_path);
    const auto size = file.tellg();
    if (size <= 0) throw std::runtime_error("RKNN model is empty: " + model_path);
    impl_->model.resize(static_cast<std::size_t>(size));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(impl_->model.data()), size);
    if (!file) throw std::runtime_error("cannot read RKNN model: " + model_path);

    auto status = rknn_init(&impl_->context, impl_->model.data(), static_cast<std::uint32_t>(impl_->model.size()), 0, nullptr);
    if (status != RKNN_SUCC) throw std::runtime_error("rknn_init failed: " + std::to_string(status));

    rknn_input_output_num io_num{};
    status = rknn_query(impl_->context, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    if (status != RKNN_SUCC || io_num.n_input != 1) {
        throw std::runtime_error("RKNN model must have exactly one input: " + std::to_string(status));
    }
    impl_->input = read_info(impl_->context, 0, true);
    impl_->outputs.reserve(io_num.n_output);
    for (std::uint32_t index = 0; index < io_num.n_output; ++index) {
        impl_->outputs.push_back(read_info(impl_->context, index, false));
    }
}

RknnDetector::~RknnDetector() = default;
const RknnTensorInfo& RknnDetector::input_info() const noexcept { return impl_->input; }
const std::vector<RknnTensorInfo>& RknnDetector::output_info() const noexcept { return impl_->outputs; }

std::vector<RknnOutput> RknnDetector::infer(const PreprocessedImage& input) {
    if (input.type != TensorType::UINT8 && input.type != TensorType::FLOAT32) {
        throw std::invalid_argument("RKNN input source must be UINT8 or FLOAT32");
    }
    rknn_input native_input{};
    native_input.index = 0;
    native_input.buf = const_cast<std::uint8_t*>(input.bytes.data());
    native_input.size = static_cast<std::uint32_t>(input.bytes.size());
    native_input.pass_through = 0;
    native_input.type = native_type(input.type);
    native_input.fmt = native_layout(input.layout);
    auto status = rknn_inputs_set(impl_->context, 1, &native_input);
    if (status != RKNN_SUCC) throw std::runtime_error("rknn_inputs_set failed: " + std::to_string(status));
    status = rknn_run(impl_->context, nullptr);
    if (status != RKNN_SUCC) throw std::runtime_error("rknn_run failed: " + std::to_string(status));

    std::vector<rknn_output> native_outputs(impl_->outputs.size());
    for (auto& output : native_outputs) output.want_float = 1;
    status = rknn_outputs_get(impl_->context, static_cast<std::uint32_t>(native_outputs.size()), native_outputs.data(), nullptr);
    if (status != RKNN_SUCC) throw std::runtime_error("rknn_outputs_get failed: " + std::to_string(status));
    std::vector<RknnOutput> result;
    try {
        result.reserve(native_outputs.size());
        for (std::size_t index = 0; index < native_outputs.size(); ++index) {
            if (native_outputs[index].size % sizeof(float) != 0) throw std::runtime_error("RKNN float output has invalid byte size");
            RknnOutput output;
            output.dimensions = impl_->outputs[index].dimensions;
            output.values.resize(native_outputs[index].size / sizeof(float));
            std::memcpy(output.values.data(), native_outputs[index].buf, native_outputs[index].size);
            result.push_back(std::move(output));
        }
    } catch (...) {
        (void)rknn_outputs_release(impl_->context, static_cast<std::uint32_t>(native_outputs.size()), native_outputs.data());
        throw;
    }
    status = rknn_outputs_release(impl_->context, static_cast<std::uint32_t>(native_outputs.size()), native_outputs.data());
    if (status != RKNN_SUCC) throw std::runtime_error("rknn_outputs_release failed: " + std::to_string(status));
    return result;
}

}  // namespace smart_cat
