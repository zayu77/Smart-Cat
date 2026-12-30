#include "smart_cat/app.hpp"
#include "smart_cat/hx711.hpp"
#include "smart_cat/image.hpp"
#include "smart_cat/mqtt_publisher.hpp"
#include "smart_cat/rknn_detector.hpp"
#include "smart_cat/syn6288.hpp"
#include "smart_cat/transaction_hardware.hpp"
#include "smart_cat/transaction_pipeline.hpp"
#include "smart_cat/transaction_store.hpp"
#include "smart_cat/v4l2_camera.hpp"
#include "smart_cat/yolo_postprocess.hpp"

#include <iostream>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <thread>
#ifdef __linux__
#include <time.h>
#endif

namespace {

void print_usage(const char* program) {
    std::cout << "Usage: " << program
              << " [--version|--simulate|--self-test|--camera-smoke]\n"
              << "  --camera-smoke [device] [width] [height] [frames] [MJPG|YUYV] [--fresh]\n"
              << "  --camera-rknn-smoke <device> <width> <height> <frames> <model> [MJPG|YUYV] [conf]\n"
              << "  --rknn-info [model]\n"
              << "  --rknn-infer <image> <model> [conf]\n"
              << "  --image-info <image>\n"
              << "  --hx711-read <dout-chip> <dout-line> <sck-chip> <sck-line> <samples> [offset] [scale]\n"
              << "  --hx711-tare <dout-chip> <dout-line> <sck-chip> <sck-line> <samples>\n"
              << "  --hx711-calibrate <dout-chip> <dout-line> <sck-chip> <sck-line> <samples> <known-g> <offset>\n"
              << "  --syn6288-frame <text> [gb2312|gbk|big5|unicode]\n"
              << "  --syn6288-speak <port> <text> [baudrate] [encoding] [volume]\n"
              << "  --transaction-sim\n"
              << "  --transaction-hardware-once <model> <camera> <uart> <dout-chip> <dout-line> <sck-chip> <sck-line> <offset> <scale> [MJPG|YUYV] [timeout_s] [infer_delay_ms] [database] [topic]\n"
              << "  --transaction-hardware-loop <model> <camera> <uart> <dout-chip> <dout-line> <sck-chip> <sck-line> <offset> <scale> <count> [MJPG|YUYV] [timeout_s] [infer_delay_ms] [database] [topic]\n"
              << "  --transaction-hardware-service <model> <camera> <uart> <dout-chip> <dout-line> <sck-chip> <sck-line> <offset> <scale> [MJPG|YUYV] [timeout_s] [infer_delay_ms] [database] [topic]\n"
              << "  --store-demo <database> [online]\n"
              << "  --outbox-publish <database> <host> <port> [client_id] [qos]\n";
}

const char* tensor_type_name(smart_cat::TensorType type) {
    switch (type) {
    case smart_cat::TensorType::UINT8: return "UINT8";
    case smart_cat::TensorType::FLOAT32: return "FLOAT32";
    case smart_cat::TensorType::FLOAT16: return "FLOAT16";
    case smart_cat::TensorType::INT8: return "INT8";
    case smart_cat::TensorType::UINT16: return "UINT16";
    case smart_cat::TensorType::INT16: return "INT16";
    case smart_cat::TensorType::INT32: return "INT32";
    default: return "UNKNOWN";
    }
}

const char* tensor_layout_name(smart_cat::TensorLayout layout) {
    return layout == smart_cat::TensorLayout::NHWC ? "NHWC" : "NCHW";
}

int run_rknn_info(int argc, char** argv) {
    const std::string model = argc > 2 ? argv[2] : "models/yolo_product_detector.rknn";
    smart_cat::RknnDetector detector(model, {"apple", "banana", "orange"});
    const auto& input = detector.input_info();
    std::cout << "input: type=" << tensor_type_name(input.type)
              << " layout=" << tensor_layout_name(input.layout) << " bytes=" << input.byte_size << " dims=";
    for (const auto dimension : input.dimensions) std::cout << dimension << "x";
    std::cout << '\n';
    for (const auto& output : detector.output_info()) {
        std::cout << "output " << output.index << ": type=" << tensor_type_name(output.type)
                  << " bytes=" << output.byte_size << " dims=";
        for (const auto dimension : output.dimensions) std::cout << dimension << "x";
        std::cout << '\n';
    }
    return 0;
}

int run_image_info(int argc, char** argv) {
    if (argc < 3) throw std::invalid_argument("--image-info requires an image path");
    const auto image = smart_cat::load_image(argv[2]);
    std::cout << "image: " << argv[2] << " size=" << image.width << "x" << image.height
              << " bytes=" << image.data.size() << " format=RGB8\n";
    return 0;
}

int run_rknn_infer(int argc, char** argv) {
    if (argc < 4) throw std::invalid_argument("--rknn-infer requires an image and model path");
    const auto image = smart_cat::load_image(argv[2]);
    const std::vector<std::string> labels = {"apple", "banana", "orange"};
    smart_cat::RknnDetector detector(argv[3], labels);
    const auto& info = detector.input_info();
    if (info.dimensions.size() < 4) throw std::runtime_error("RKNN input must have four dimensions");
    const auto input_size = info.layout == smart_cat::TensorLayout::NHWC ? info.dimensions[1] : info.dimensions[2];
    smart_cat::PreprocessConfig preprocess;
    preprocess.size = input_size;
    // Match the current Python runtime configuration. RKNN accepts this source
    // tensor and performs conversion to the model's native quantized input.
    preprocess.layout = smart_cat::TensorLayout::NHWC;
    preprocess.type = smart_cat::TensorType::UINT8;
    preprocess.normalize_0_1 = false;
    const auto tensor = smart_cat::preprocess_rgb(image, preprocess);
    const auto outputs = detector.infer(tensor);
    if (outputs.empty()) throw std::runtime_error("RKNN returned no outputs");
    smart_cat::YoloDecodeConfig decode;
    decode.labels = labels;
    decode.input_size = input_size;
    decode.original_width = image.width;
    decode.original_height = image.height;
    decode.confidence_threshold = argc > 4 ? std::stof(argv[4]) : 0.25F;
    decode.output_dimensions = outputs.front().dimensions;
    const auto detections = smart_cat::decode_yolo_output(
        outputs.front().values.data(), outputs.front().values.size(), decode);
    std::cout << "image=" << argv[2] << " detections=" << detections.size() << '\n';
    for (const auto& detection : detections) {
        std::cout << detection.product_id << " confidence=" << detection.confidence
                  << " box=" << detection.x1 << "," << detection.y1 << ","
                  << detection.x2 << "," << detection.y2 << '\n';
    }
    return 0;
}

int run_camera_smoke(int argc, char** argv) {
    smart_cat::CameraConfig config;
    if (argc > 2) config.device = argv[2];
    if (argc > 3) config.width = static_cast<std::uint32_t>(std::stoul(argv[3]));
    if (argc > 4) config.height = static_cast<std::uint32_t>(std::stoul(argv[4]));
    const int frames = argc > 5 ? std::stoi(argv[5]) : 3;
    if (argc > 6) config.pixel_format = argv[6];
    const bool fresh = argc == 8 && std::string_view(argv[7]) == "--fresh";
    if (argc > 7 && !fresh) throw std::invalid_argument("expected --fresh");
    if (frames < 1) {
        throw std::invalid_argument("frames must be positive");
    }

    smart_cat::V4L2Camera camera(config);
    camera.open();
    std::cout << "camera opened: " << config.device << " requested=" << config.width << "x"
              << config.height << " " << config.pixel_format << '\n';
    std::uint64_t cutoff_ns = 0;
    if (fresh) {
#ifdef __linux__
        timespec now{};
        if (::clock_gettime(CLOCK_MONOTONIC, &now) != 0) throw std::runtime_error("clock_gettime failed");
        cutoff_ns = static_cast<std::uint64_t>(now.tv_sec) * 1000000000ULL + now.tv_nsec;
        std::cout << "cutoff_ns=" << cutoff_ns << '\n';
#else
        throw std::runtime_error("--fresh requires Linux");
#endif
    }
    for (int index = 0; index < frames; ++index) {
        const auto frame = fresh ? camera.read_frame_after(cutoff_ns) : camera.read_frame();
        std::cout << "frame " << (index + 1)
                  << ": sequence=" << frame.sequence
                  << " timestamp_ns=" << frame.timestamp_ns
                  << " monotonic=" << frame.timestamp_monotonic
                  << " bytes=" << frame.data.size()
                  << " actual=" << frame.width << "x" << frame.height
                  << " format=" << frame.pixel_format << '\n';
    }
    return 0;
}

double elapsed_ms(const std::chrono::steady_clock::time_point start,
                  const std::chrono::steady_clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - start).count();
}

int run_camera_rknn_smoke(int argc, char** argv) {
    if (argc < 7) {
        throw std::invalid_argument(
            "--camera-rknn-smoke requires device, width, height, frames and model");
    }
    smart_cat::CameraConfig camera_config;
    camera_config.device = argv[2];
    camera_config.width = static_cast<std::uint32_t>(std::stoul(argv[3]));
    camera_config.height = static_cast<std::uint32_t>(std::stoul(argv[4]));
    const int frames = std::stoi(argv[5]);
    const std::string model = argv[6];
    if (argc > 7) camera_config.pixel_format = argv[7];
    const float confidence = argc > 8 ? std::stof(argv[8]) : 0.25F;
    if (frames < 1) throw std::invalid_argument("frames must be positive");
    if (confidence < 0.0F || confidence > 1.0F) {
        throw std::invalid_argument("confidence must be between 0 and 1");
    }

    const std::vector<std::string> labels = {"apple", "banana", "orange"};
    const auto init_start = std::chrono::steady_clock::now();
    smart_cat::RknnDetector detector(model, labels);
    const auto init_end = std::chrono::steady_clock::now();
    const auto& input_info = detector.input_info();
    if (input_info.dimensions.size() < 4) throw std::runtime_error("RKNN input must have four dimensions");
    const auto input_size = input_info.layout == smart_cat::TensorLayout::NHWC
        ? input_info.dimensions[1] : input_info.dimensions[2];
    smart_cat::V4L2Camera camera(camera_config);
    camera.open();
    std::cout << "camera rknn opened: " << camera_config.device << " requested="
              << camera_config.width << "x" << camera_config.height << " "
              << camera_config.pixel_format << " model=" << model
              << " input=" << input_size << " init_ms="
              << elapsed_ms(init_start, init_end) << '\n';

    for (int index = 0; index < frames; ++index) {
        const auto total_start = std::chrono::steady_clock::now();
        const auto capture_start = total_start;
        const auto frame = camera.read_frame();
        const auto capture_end = std::chrono::steady_clock::now();
        const auto decode_start = capture_end;
        smart_cat::RgbImage image;
        if (frame.pixel_format == "MJPG") {
            image = smart_cat::load_image_memory(frame.data.data(), frame.data.size(), "MJPG camera frame");
        } else if (frame.pixel_format == "YUYV") {
            image = smart_cat::yuyv_to_rgb(frame.data.data(), frame.data.size(), frame.width, frame.height);
        } else {
            throw std::runtime_error("unsupported camera frame format: " + frame.pixel_format);
        }
        const auto decode_end = std::chrono::steady_clock::now();
        smart_cat::PreprocessConfig preprocess;
        preprocess.size = input_size;
        preprocess.layout = smart_cat::TensorLayout::NHWC;
        preprocess.type = smart_cat::TensorType::UINT8;
        const auto preprocess_start = decode_end;
        const auto tensor = smart_cat::preprocess_rgb(image, preprocess);
        const auto preprocess_end = std::chrono::steady_clock::now();
        const auto infer_start = preprocess_end;
        const auto outputs = detector.infer(tensor);
        const auto infer_end = std::chrono::steady_clock::now();
        if (outputs.empty()) throw std::runtime_error("RKNN returned no outputs");
        smart_cat::YoloDecodeConfig decode;
        decode.labels = labels;
        decode.input_size = input_size;
        decode.original_width = image.width;
        decode.original_height = image.height;
        decode.confidence_threshold = confidence;
        decode.output_dimensions = outputs.front().dimensions;
        const auto postprocess_start = infer_end;
        const auto detections = smart_cat::decode_yolo_output(
            outputs.front().values.data(), outputs.front().values.size(), decode);
        const auto postprocess_end = std::chrono::steady_clock::now();
        std::cout << "frame " << (index + 1)
                  << ": sequence=" << frame.sequence
                  << " image=" << image.width << "x" << image.height
                  << " detections=" << detections.size()
                  << " capture_ms=" << elapsed_ms(capture_start, capture_end)
                  << " decode_ms=" << elapsed_ms(decode_start, decode_end)
                  << " preprocess_ms=" << elapsed_ms(preprocess_start, preprocess_end)
                  << " infer_ms=" << elapsed_ms(infer_start, infer_end)
                  << " postprocess_ms=" << elapsed_ms(postprocess_start, postprocess_end)
                  << " total_ms=" << elapsed_ms(total_start, postprocess_end) << '\n';
        for (const auto& detection : detections) {
            std::cout << "  " << detection.product_id << " confidence=" << detection.confidence
                      << " box=" << detection.x1 << "," << detection.y1 << ","
                      << detection.x2 << "," << detection.y2 << '\n';
        }
    }
    return 0;
}

int run_hx711_read(int argc, char** argv) {
    if (argc < 7) {
        throw std::invalid_argument(
            "--hx711-read requires dout-chip, dout-line, sck-chip, sck-line and samples");
    }
    smart_cat::Hx711Config config;
    config.dout_chip = argv[2];
    config.dout_line = static_cast<std::uint32_t>(std::stoul(argv[3]));
    config.sck_chip = argv[4];
    config.sck_line = static_cast<std::uint32_t>(std::stoul(argv[5]));
    const auto samples = static_cast<std::size_t>(std::stoul(argv[6]));
    if (argc > 7) config.offset = std::stod(argv[7]);
    if (argc > 8) config.scale = std::stod(argv[8]);
    smart_cat::Hx711 hx711(config);
    hx711.open();
    const auto values = hx711.read_values(samples);
    const auto raw = smart_cat::filter_hx711_raw(values);
    std::cout << "samples=" << values.size() << " raw_filtered=" << raw
              << " weight_g=" << smart_cat::hx711_grams_from_raw(raw, config) << '\n';
    for (std::size_t index = 0; index < values.size(); ++index) {
        std::cout << "sample[" << (index + 1) << "]=" << values[index] << '\n';
    }
    return 0;
}

smart_cat::Hx711Config parse_hx711_config(int argc, char** argv, std::size_t& samples_index) {
    if (argc < 7) throw std::invalid_argument("HX711 command requires chip and line arguments");
    smart_cat::Hx711Config config;
    config.dout_chip = argv[2];
    config.dout_line = static_cast<std::uint32_t>(std::stoul(argv[3]));
    config.sck_chip = argv[4];
    config.sck_line = static_cast<std::uint32_t>(std::stoul(argv[5]));
    samples_index = 6;
    return config;
}

int run_hx711_tare(int argc, char** argv) {
    std::size_t samples_index = 0;
    auto config = parse_hx711_config(argc, argv, samples_index);
    const auto samples = static_cast<std::size_t>(std::stoul(argv[samples_index]));
    smart_cat::Hx711 hx711(config);
    hx711.open();
    const auto raw = smart_cat::filter_hx711_raw(hx711.read_values(samples));
    std::cout << "offset=" << raw << '\n';
    return 0;
}

int run_hx711_calibrate(int argc, char** argv) {
    if (argc < 9) {
        throw std::invalid_argument(
            "--hx711-calibrate requires chip, line, samples, known-g and offset");
    }
    std::size_t samples_index = 0;
    auto config = parse_hx711_config(argc, argv, samples_index);
    const auto samples = static_cast<std::size_t>(std::stoul(argv[samples_index]));
    const double known_weight = std::stod(argv[7]);
    config.offset = std::stod(argv[8]);
    if (!(known_weight > 0.0)) throw std::invalid_argument("known weight must be positive");
    smart_cat::Hx711 hx711(config);
    hx711.open();
    const auto raw = smart_cat::filter_hx711_raw(hx711.read_values(samples));
    const double delta = raw - config.offset;
    if (std::abs(delta) < 1.0e-9) throw std::runtime_error("known weight did not change HX711 raw value");
    const double scale = delta / known_weight;
    std::cout << "raw=" << raw << " offset=" << config.offset
              << " delta=" << delta << " scale=" << scale << " raw_per_g\n";
    return 0;
}

int run_syn6288_frame(int argc, char** argv) {
    if (argc < 3) throw std::invalid_argument("--syn6288-frame requires text");
    smart_cat::Syn6288Config config;
    if (argc > 3) config.encoding = smart_cat::parse_syn6288_encoding(argv[3]);
    const auto frame = smart_cat::build_syn6288_frame(argv[2], config);
    std::cout << "encoding=" << smart_cat::syn6288_encoding_name(config.encoding)
              << " bytes=" << frame.size() << " frame=";
    for (const auto value : frame) {
        std::cout << std::hex << (value < 16 ? "0" : "") << static_cast<int>(value) << ' ';
    }
    std::cout << std::dec << '\n';
    return 0;
}

int run_syn6288_speak(int argc, char** argv) {
    if (argc < 4) throw std::invalid_argument("--syn6288-speak requires port and text");
    smart_cat::Syn6288Config config;
    config.port = argv[2];
    // Keep board-side validation silent unless an explicit volume is supplied.
    config.volume = 0;
    if (argc > 4) config.baudrate = std::stoi(argv[4]);
    if (argc > 5) config.encoding = smart_cat::parse_syn6288_encoding(argv[5]);
    if (argc > 6) config.volume = std::stoi(argv[6]);
    const auto frame = smart_cat::build_syn6288_frame(argv[3], config);
    smart_cat::Syn6288Uart uart(config);
    uart.open();
    const auto response = uart.speak(argv[3], true);
    std::cout << "sent port=" << config.port << " bytes=" << frame.size();
    if (!response.empty()) {
        std::cout << " response=";
        for (const auto value : response) {
            std::cout << std::hex << static_cast<int>(value) << ' ';
        }
        std::cout << std::dec;
    }
    std::cout << '\n';
    return 0;
}

int run_transaction_sim() {
    smart_cat::TransactionPipelineConfig config;
    config.trigger_threshold_g = 20.0;
    config.empty_threshold_g = 5.0;
    config.stable_delta_g = 2.0;
    config.guard_delta_g = 10.0;
    config.stable_samples = 3;
    config.stable_duration = std::chrono::milliseconds(0);
    config.empty_samples = 2;
    smart_cat::TransactionPipeline pipeline(
        config,
        [](const smart_cat::CaptureRequest& request) -> std::optional<std::uint64_t> {
            return request.transaction_id * 1000U + 1U;
        },
        [](const smart_cat::InferenceRequest&) {
            smart_cat::InferenceResult result;
            result.product_id = "apple";
            result.confidence = 0.95;
            result.speech_text = "静音演示";
            return result;
        },
        [](const smart_cat::SpeechRequest&) {},
        [](const smart_cat::PipelineEvent& event) {
            std::cout << "transaction " << event.transaction_id << " " << event.type
                      << " state=" << smart_cat::transaction_state_name(event.state)
                      << " detail=" << event.detail << '\n';
        });
    pipeline.start();
    pipeline.submit_weight({1, 100.0, 0.0});
    pipeline.submit_weight({2, 101.0, 0.0});
    pipeline.submit_weight({3, 100.0, 0.0});
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    pipeline.submit_weight({4, 0.0, 0.0});
    pipeline.submit_weight({5, 0.0, 0.0});
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    pipeline.stop();
    return 0;
}

smart_cat::HardwareTransactionConfig parse_hardware_transaction_config(int argc, char** argv, bool loop) {
    if (argc < (loop ? 12 : 11)) {
        throw std::invalid_argument(
            "hardware transaction requires model, camera, uart, GPIO lines, offset and scale");
    }
    smart_cat::HardwareTransactionConfig config;
    config.model_path = argv[2];
    config.camera_device = argv[3];
    config.uart_port = argv[4];
    config.hx711.dout_chip = argv[5];
    config.hx711.dout_line = static_cast<std::uint32_t>(std::stoul(argv[6]));
    config.hx711.sck_chip = argv[7];
    config.hx711.sck_line = static_cast<std::uint32_t>(std::stoul(argv[8]));
    config.hx711.offset = std::stod(argv[9]);
    config.hx711.scale = std::stod(argv[10]);
    if (loop) {
        config.target_transactions = std::stoi(argv[11]);
        if (argc > 12) config.camera_format = argv[12];
        if (argc > 13) config.max_wait_seconds = std::stoi(argv[13]);
        if (argc > 14) config.inference_delay_ms = std::stoi(argv[14]);
        if (argc > 15) config.database_path = argv[15];
        if (argc > 16) config.mqtt_topic = argv[16];
    } else {
        if (argc > 11) config.camera_format = argv[11];
        if (argc > 12) config.max_wait_seconds = std::stoi(argv[12]);
        if (argc > 13) config.inference_delay_ms = std::stoi(argv[13]);
        if (argc > 14) config.database_path = argv[14];
        if (argc > 15) config.mqtt_topic = argv[15];
    }
    return config;
}

int run_transaction_hardware_once(int argc, char** argv) {
    auto config = parse_hardware_transaction_config(argc, argv, false);
    return smart_cat::run_hardware_transaction_once(config, std::cout);
}

int run_transaction_hardware_loop(int argc, char** argv) {
    auto config = parse_hardware_transaction_config(argc, argv, true);
    return smart_cat::run_hardware_transaction_once(config, std::cout);
}

int run_transaction_hardware_service(int argc, char** argv) {
    auto config = parse_hardware_transaction_config(argc, argv, false);
    config.target_transactions = std::numeric_limits<int>::max();
    config.max_wait_seconds = std::numeric_limits<int>::max();
    return smart_cat::run_hardware_transaction_once(config, std::cout);
}

int run_store_demo(int argc, char** argv) {
    if (argc < 3) throw std::invalid_argument("--store-demo requires a database path");
    smart_cat::TransactionStore store(argv[2]);
    store.open();
    store.initialize_schema();
    smart_cat::TransactionRecord record;
    record.transaction_id = "store-demo";
    record.created_at = "2026-12-25T00:00:00Z";
    record.status = "accepted";
    record.product_id = "apple";
    record.confidence = 0.94;
    record.weight_g = 650.0;
    record.total_price = 12.87;
    record.payload_json = R"({"transaction_id":"store-demo","status":"accepted"})";
    store.commit_transaction(record, "smart-cat/transactions");
    const bool online = argc > 3 && std::string_view(argv[3]) == "online";
    const auto published = smart_cat::flush_outbox(
        store,
        [online](const smart_cat::OutboxMessage& message) {
            std::cout << "publish topic=" << message.topic << " transaction="
                      << message.transaction_id << " online=" << online << '\n';
            return online;
        });
    std::cout << "pending=" << store.pending_count() << " published=" << published << '\n';
    return 0;
}

int run_outbox_publish(int argc, char** argv) {
    if (argc < 5) throw std::invalid_argument("--outbox-publish requires database, host and port");
    smart_cat::TransactionStore store(argv[2]);
    store.open();
    store.initialize_schema();
    smart_cat::MqttConfig config;
    config.host = argv[3];
    config.port = static_cast<std::uint16_t>(std::stoul(argv[4]));
    if (argc > 5) config.client_id = argv[5];
    if (argc > 6) config.qos = std::stoi(argv[6]);
    smart_cat::MqttPublisher publisher(config);
    publisher.connect();
    const auto published = smart_cat::flush_outbox(
        store,
        [&](const smart_cat::OutboxMessage& message) {
            publisher.publish(message.topic, message.payload_json);
            return true;
        });
    publisher.disconnect();
    std::cout << "published=" << published << " pending=" << store.pending_count() << '\n';
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 1 || std::string_view(argv[1]) == "--simulate") {
        return smart_cat::run_simulation(std::cout) ? 0 : 1;
    }
    if (std::string_view(argv[1]) == "--version") {
        std::cout << smart_cat::build_summary() << '\n';
        return 0;
    }
    if (std::string_view(argv[1]) == "--self-test") {
        return smart_cat::run_simulation(std::cout) ? 0 : 1;
    }
    if (std::string_view(argv[1]) == "--camera-smoke") {
        try {
            return run_camera_smoke(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "camera smoke failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--camera-rknn-smoke") {
        try {
            return run_camera_rknn_smoke(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "camera rknn smoke failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--rknn-info") {
        try {
            return run_rknn_info(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "rknn info failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--image-info") {
        try {
            return run_image_info(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "image info failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--rknn-infer") {
        try {
            return run_rknn_infer(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "rknn infer failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--hx711-read") {
        try {
            return run_hx711_read(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "hx711 read failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--syn6288-frame") {
        try {
            return run_syn6288_frame(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "syn6288 frame failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--hx711-tare") {
        try {
            return run_hx711_tare(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "hx711 tare failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--hx711-calibrate") {
        try {
            return run_hx711_calibrate(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "hx711 calibration failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--syn6288-speak") {
        try {
            return run_syn6288_speak(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "syn6288 speak failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--transaction-sim") {
        try {
            return run_transaction_sim();
        } catch (const std::exception& error) {
            std::cerr << "transaction simulation failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--transaction-hardware-once") {
        try {
            return run_transaction_hardware_once(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "hardware transaction failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--transaction-hardware-loop") {
        try {
            return run_transaction_hardware_loop(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "hardware transaction loop failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--transaction-hardware-service") {
        try {
            return run_transaction_hardware_service(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "hardware transaction service failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--store-demo") {
        try {
            return run_store_demo(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "store demo failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--outbox-publish") {
        try {
            return run_outbox_publish(argc, argv);
        } catch (const std::exception& error) {
            std::cerr << "outbox publish failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h") {
        print_usage(argv[0]);
        return 0;
    }

    std::cerr << "Unknown option: " << argv[1] << '\n';
    print_usage(argv[0]);
    return 2;
}
