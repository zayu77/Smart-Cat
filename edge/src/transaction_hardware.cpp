#include "smart_cat/transaction_hardware.hpp"

#include "smart_cat/image.hpp"
#include "smart_cat/rknn_detector.hpp"
#include "smart_cat/syn6288.hpp"
#include "smart_cat/transaction_pipeline.hpp"
#include "smart_cat/transaction_store.hpp"
#include "smart_cat/v4l2_camera.hpp"
#include "smart_cat/yolo_postprocess.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <exception>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace smart_cat {
namespace {

std::uint64_t monotonic_now_ns() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

std::string utc_now() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &time);
#else
    gmtime_r(&time, &utc);
#endif
    std::ostringstream output;
    output << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return output.str();
}

std::string transaction_payload(std::uint64_t transaction_id, const std::string& product_id,
                                double confidence, double weight_g) {
    std::ostringstream output;
    output << std::fixed << std::setprecision(6)
           << "{\"transaction_id\":\"" << transaction_id
           << "\",\"status\":\"accepted\",\"product_id\":\"" << product_id
           << "\",\"confidence\":" << confidence
           << ",\"weight_g\":" << weight_g << "}";
    return output.str();
}

std::string product_speech(const std::string& product_id, double confidence) {
    std::string name = product_id;
    if (product_id == "apple") name = "苹果";
    else if (product_id == "banana") name = "香蕉";
    else if (product_id == "orange") name = "橙子";
    return name + "，置信度" + std::to_string(confidence);
}

}  // namespace

int run_hardware_transaction_once(const HardwareTransactionConfig& config, std::ostream& output) {
    if (config.target_transactions < 1) throw std::invalid_argument("target transaction count must be positive");
    if (config.max_wait_seconds < 1) throw std::invalid_argument("transaction timeout must be positive");
    if (config.inference_delay_ms < 0) throw std::invalid_argument("inference delay must be non-negative");
    const std::vector<std::string> labels = {"apple", "banana", "orange"};
    CameraConfig camera_config;
    camera_config.device = config.camera_device;
    camera_config.width = config.camera_width;
    camera_config.height = config.camera_height;
    camera_config.pixel_format = config.camera_format;

    V4L2Camera camera(camera_config);
    Hx711 hx711(config.hx711);
    camera.open();
    hx711.open();

    std::mutex output_mutex;
    auto print = [&](const std::string& line) {
        std::lock_guard<std::mutex> lock(output_mutex);
        output << line << '\n' << std::flush;
    };
    std::mutex frame_mutex;
    std::unordered_map<std::uint64_t, std::shared_ptr<RgbImage>> frames;
    std::unordered_map<std::uint64_t, double> transaction_weights;
    std::unordered_map<std::uint64_t, InferenceResult> transaction_results;
    std::mutex transaction_data_mutex;

    std::unique_ptr<TransactionStore> store;
    if (!config.database_path.empty()) {
        store = std::make_unique<TransactionStore>(config.database_path);
        store->open();
        store->initialize_schema();
        print("transaction store=" + config.database_path + " topic=" + config.mqtt_topic);
    }

    TransactionPipelineConfig pipeline_config;
    pipeline_config.trigger_threshold_g = config.trigger_threshold_g;
    pipeline_config.empty_threshold_g = config.empty_threshold_g;
    pipeline_config.stable_delta_g = config.stable_delta_g;
    pipeline_config.guard_delta_g = config.guard_delta_g;
    pipeline_config.stable_samples = config.stable_samples;
    pipeline_config.stable_duration = std::chrono::milliseconds(config.stable_duration_ms);
    pipeline_config.empty_samples = config.empty_samples;

    std::mutex done_mutex;
    std::condition_variable done_condition;
    bool transaction_completed = false;
    std::size_t completed_count = 0;
    bool pipeline_error = false;

    TransactionPipeline pipeline(
        pipeline_config,
        [&](const CaptureRequest& request) -> std::optional<std::uint64_t> {
            const auto frame = camera.read_frame_after(request.stable_timestamp_ns);
            RgbImage image;
            if (frame.pixel_format == "MJPG") {
                image = load_image_memory(frame.data.data(), frame.data.size(), "MJPG camera frame");
            } else if (frame.pixel_format == "YUYV") {
                image = yuyv_to_rgb(frame.data.data(), frame.data.size(), frame.width, frame.height);
            } else {
                throw std::runtime_error("unsupported camera format: " + frame.pixel_format);
            }
            {
                std::lock_guard<std::mutex> lock(frame_mutex);
                frames[frame.sequence] = std::make_shared<RgbImage>(std::move(image));
            }
            {
                std::lock_guard<std::mutex> lock(transaction_data_mutex);
                transaction_weights[request.transaction_id] = request.stable_weight_g;
            }
            print("capture transaction=" + std::to_string(request.transaction_id) +
                  " sequence=" + std::to_string(frame.sequence));
            return frame.sequence;
        },
        [&](const InferenceRequest& request) {
            if (config.inference_delay_ms > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(config.inference_delay_ms));
            }
            std::shared_ptr<RgbImage> image;
            {
                std::lock_guard<std::mutex> lock(frame_mutex);
                const auto iterator = frames.find(request.frame_sequence);
                if (iterator == frames.end()) throw std::runtime_error("captured frame is unavailable");
                image = iterator->second;
                frames.erase(iterator);
            }
            RknnDetector detector(config.model_path, labels);
            const auto& input = detector.input_info();
            if (input.dimensions.size() < 4) throw std::runtime_error("RKNN input must have four dimensions");
            const auto input_size = input.layout == TensorLayout::NHWC ? input.dimensions[1] : input.dimensions[2];
            PreprocessConfig preprocess;
            preprocess.size = input_size;
            preprocess.layout = TensorLayout::NHWC;
            preprocess.type = TensorType::UINT8;
            const auto tensor = preprocess_rgb(*image, preprocess);
            const auto outputs = detector.infer(tensor);
            if (outputs.empty()) throw std::runtime_error("RKNN returned no outputs");
            YoloDecodeConfig decode;
            decode.labels = labels;
            decode.input_size = input_size;
            decode.original_width = image->width;
            decode.original_height = image->height;
            decode.confidence_threshold = config.confidence_threshold;
            decode.output_dimensions = outputs.front().dimensions;
            const auto detections = decode_yolo_output(
                outputs.front().values.data(), outputs.front().values.size(), decode);
            InferenceResult result;
            result.transaction_id = request.transaction_id;
            if (detections.empty()) {
                result.product_id = "unknown";
                result.speech_text = "未识别商品";
            } else {
                result.product_id = detections.front().product_id;
                result.confidence = detections.front().confidence;
                result.speech_text = product_speech(result.product_id, result.confidence);
            }
            print("inference transaction=" + std::to_string(request.transaction_id) +
                  " product=" + result.product_id + " confidence=" + std::to_string(result.confidence));
            return result;
        },
        [&](const SpeechRequest& request) {
            Syn6288Config uart_config;
            uart_config.port = config.uart_port;
            uart_config.baudrate = config.uart_baudrate;
            uart_config.encoding = parse_syn6288_encoding(config.uart_encoding);
            uart_config.volume = 0;
            Syn6288Uart uart(uart_config);
            uart.open();
            const auto response = uart.speak(request.text, true);
            print("speech transaction=" + std::to_string(request.transaction_id) +
                  " bytes=" + std::to_string(request.text.size()) +
                  " response_bytes=" + std::to_string(response.size()));
        },
        [&](const PipelineEvent& event) {
            print("transaction=" + std::to_string(event.transaction_id) +
                  " type=" + event.type + " state=" + transaction_state_name(event.state) +
                  " detail=" + event.detail);
            if (event.type == "completed") {
                if (store) {
                    try {
                        std::optional<InferenceResult> result;
                        double weight_g = 0.0;
                        {
                            std::lock_guard<std::mutex> data_lock(transaction_data_mutex);
                            const auto result_iterator = transaction_results.find(event.transaction_id);
                            if (result_iterator != transaction_results.end()) {
                                result = result_iterator->second;
                                transaction_results.erase(result_iterator);
                            }
                            const auto weight_iterator = transaction_weights.find(event.transaction_id);
                            if (weight_iterator != transaction_weights.end()) {
                                weight_g = weight_iterator->second;
                                transaction_weights.erase(weight_iterator);
                            }
                        }
                        if (!result) throw std::runtime_error("inference result unavailable for completed transaction");
                        TransactionRecord record;
                        record.transaction_id = std::to_string(event.transaction_id);
                        record.created_at = utc_now();
                        record.status = "accepted";
                        record.product_id = result->product_id;
                        record.confidence = result->confidence;
                        record.weight_g = weight_g;
                        record.total_price = 0.0;
                        record.payload_json = transaction_payload(
                            event.transaction_id, result->product_id, result->confidence, weight_g);
                        store->commit_transaction(record, config.mqtt_topic);
                        print("stored transaction=" + record.transaction_id +
                              " pending=" + std::to_string(store->pending_count()));
                    } catch (const std::exception& error) {
                        print("storage_error transaction=" + std::to_string(event.transaction_id) +
                              " detail=" + error.what());
                        std::lock_guard<std::mutex> lock(done_mutex);
                        pipeline_error = true;
                        done_condition.notify_one();
                        return;
                    }
                }
                std::lock_guard<std::mutex> lock(done_mutex);
                transaction_completed = true;
                ++completed_count;
            } else if (event.type == "inferred" && event.inference) {
                std::lock_guard<std::mutex> data_lock(transaction_data_mutex);
                transaction_results[event.transaction_id] = *event.inference;
            } else if (event.type == "worker_error" || event.type == "capture_error" ||
                       event.type == "inference_error" || event.type == "speech_error") {
                std::lock_guard<std::mutex> lock(done_mutex);
                pipeline_error = true;
            } else if (event.type == "empty") {
                std::lock_guard<std::mutex> lock(done_mutex);
                if (transaction_completed && completed_count >= static_cast<std::size_t>(config.target_transactions)) {
                    done_condition.notify_one();
                }
            }
        });

    std::atomic<bool> stop_weight{false};
    std::exception_ptr weight_error;
    pipeline.start();
    std::thread weight_thread([&] {
        try {
            while (!stop_weight.load()) {
                const auto values = hx711.read_values(1);
                const auto raw = filter_hx711_raw(values);
                const auto grams = hx711_grams_from_raw(raw, config.hx711);
                if (!pipeline.submit_weight({monotonic_now_ns(), grams, raw})) break;
            }
        } catch (...) {
            weight_error = std::current_exception();
            stop_weight = true;
            {
                std::lock_guard<std::mutex> lock(done_mutex);
                pipeline_error = true;
            }
            done_condition.notify_one();
        }
    });

    {
        std::unique_lock<std::mutex> lock(done_mutex);
        const bool finished = done_condition.wait_for(
            lock, std::chrono::seconds(config.max_wait_seconds), [&] {
                return pipeline_error ||
                    (transaction_completed &&
                     completed_count >= static_cast<std::size_t>(config.target_transactions) &&
                     pipeline.state() == TransactionState::IDLE);
            });
        if (!finished) print("hardware transaction timeout");
    }
    stop_weight = true;
    if (weight_thread.joinable()) weight_thread.join();
    pipeline.stop();
    camera.close();
    hx711.close();
    if (weight_error) std::rethrow_exception(weight_error);
    return pipeline_error ? 1 :
        (completed_count >= static_cast<std::size_t>(config.target_transactions) ? 0 : 2);
}

}  // namespace smart_cat
