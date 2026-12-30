#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace smart_cat {

enum class TransactionState { IDLE, WAIT_STABLE, CAPTURE, INFER, SPEAK, WAIT_REMOVE, ERROR };

const char* transaction_state_name(TransactionState state) noexcept;

struct WeightSample {
    std::uint64_t timestamp_ns = 0;
    double grams = 0.0;
    double raw = 0.0;
};

struct CaptureRequest {
    std::uint64_t transaction_id = 0;
    std::uint64_t stable_timestamp_ns = 0;
    double stable_weight_g = 0.0;
};

struct InferenceRequest {
    std::uint64_t transaction_id = 0;
    std::uint64_t frame_sequence = 0;
};

struct InferenceResult {
    std::uint64_t transaction_id = 0;
    std::string product_id;
    double confidence = 0.0;
    std::string speech_text;
};

struct SpeechRequest {
    std::uint64_t transaction_id = 0;
    std::string text;
};

struct PipelineEvent {
    TransactionState state = TransactionState::IDLE;
    std::uint64_t transaction_id = 0;
    std::string type;
    std::string detail;
    std::optional<InferenceResult> inference;
};

struct TransactionPipelineConfig {
    double trigger_threshold_g = 20.0;
    double empty_threshold_g = 5.0;
    double stable_delta_g = 2.0;
    double guard_delta_g = 20.0;
    std::size_t stable_samples = 3;
    std::chrono::milliseconds stable_duration{800};
    std::size_t empty_samples = 3;
    std::size_t queue_capacity = 16;
};

using CaptureHandler = std::function<std::optional<std::uint64_t>(const CaptureRequest&)>;
using InferenceHandler = std::function<InferenceResult(const InferenceRequest&)>;
using SpeechHandler = std::function<void(const SpeechRequest&)>;
using PipelineEventSink = std::function<void(const PipelineEvent&)>;

class TransactionPipeline {
public:
    TransactionPipeline(TransactionPipelineConfig config,
                        CaptureHandler capture,
                        InferenceHandler inference,
                        SpeechHandler speech,
                        PipelineEventSink event_sink = {});
    ~TransactionPipeline();

    TransactionPipeline(const TransactionPipeline&) = delete;
    TransactionPipeline& operator=(const TransactionPipeline&) = delete;

    void start();
    void stop() noexcept;
    bool submit_weight(WeightSample sample);
    TransactionState state() const noexcept;
    std::uint64_t current_transaction_id() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace smart_cat
