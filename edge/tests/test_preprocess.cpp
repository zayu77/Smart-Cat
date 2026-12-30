#include "smart_cat/image.hpp"
#include "smart_cat/yolo_postprocess.hpp"

#include <cassert>
#include <cmath>
#include <vector>
#include <cstdint>

int main() {
    smart_cat::RgbImage image{2, 2, {
        255, 0, 0,    0, 255, 0,
        0, 0, 255,    255, 255, 255,
    }};
    const auto resized = smart_cat::resize_rgb(image, 2, 2);
    assert(resized.data == image.data);

    smart_cat::PreprocessConfig nhwc;
    nhwc.size = 2;
    nhwc.layout = smart_cat::TensorLayout::NHWC;
    nhwc.type = smart_cat::TensorType::UINT8;
    const auto nhwc_tensor = smart_cat::preprocess_rgb(image, nhwc);
    assert(nhwc_tensor.bytes == image.data);

    smart_cat::PreprocessConfig nchw = nhwc;
    nchw.layout = smart_cat::TensorLayout::NCHW;
    const auto nchw_tensor = smart_cat::preprocess_rgb(image, nchw);
    assert(nchw_tensor.bytes.size() == image.data.size());
    assert(nchw_tensor.bytes[0] == 255 && nchw_tensor.bytes[1] == 0);
    assert(nchw_tensor.bytes[4] == 0 && nchw_tensor.bytes[5] == 255);
    assert(nchw_tensor.bytes[8] == 0 && nchw_tensor.bytes[10] == 255);

    const std::vector<std::uint8_t> ppm = {
        'P', '6', '\n', '2', ' ', '1', '\n', '2', '5', '5', '\n',
        255, 0, 0, 0, 255, 0,
    };
    const auto memory_image = smart_cat::load_image_memory(ppm.data(), ppm.size(), "test PPM");
    assert(memory_image.width == 2 && memory_image.height == 1);
    assert(memory_image.data == std::vector<std::uint8_t>({255, 0, 0, 0, 255, 0}));

    const std::vector<std::uint8_t> yuyv = {128, 128, 128, 128};
    const auto gray = smart_cat::yuyv_to_rgb(yuyv.data(), yuyv.size(), 2, 1);
    assert(gray.width == 2 && gray.height == 1 && gray.data.size() == 6);
    for (const auto value : gray.data) assert(value >= 125 && value <= 130);

    const std::vector<float> output = {
        0.50F, 0.50F, 0.40F, 0.40F, 0.90F, 0.10F, 0.05F,
        0.52F, 0.50F, 0.40F, 0.40F, 0.80F, 0.10F, 0.05F,
        0.20F, 0.20F, 0.10F, 0.10F, 0.05F, 0.95F, 0.05F,
    };
    smart_cat::YoloDecodeConfig decode;
    decode.labels = {"apple", "banana", "orange"};
    decode.original_width = 640;
    decode.original_height = 480;
    decode.output_dimensions = {1, 3, 7};
    const auto detections = smart_cat::decode_yolo_output(output.data(), output.size(), decode);
    assert(detections.size() == 2);
    assert(detections[0].product_id == "banana");
    assert(detections[1].product_id == "apple");
    assert(std::fabs(detections[1].x1 - 192.0F) < 0.01F);
    assert(std::fabs(detections[1].y1 - 144.0F) < 0.01F);

    const std::vector<float> channels_first = {
        0.50F, 0.20F, 0.52F, 0.20F,
        0.50F, 0.20F, 0.50F, 0.20F,
        0.40F, 0.10F, 0.40F, 0.10F,
        0.40F, 0.10F, 0.40F, 0.10F,
        0.90F, 0.05F, 0.80F, 0.95F,
        0.10F, 0.97F, 0.10F, 0.02F,
        0.05F, 0.05F, 0.05F, 0.03F,
    };
    decode.output_dimensions = {1, 7, 4};
    const auto transposed = smart_cat::decode_yolo_output(channels_first.data(), channels_first.size(), decode);
    assert(transposed.size() == 3);
    assert(transposed[0].product_id == "banana");
    return 0;
}
