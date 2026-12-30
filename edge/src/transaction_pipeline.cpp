#include "smart_cat/transaction_pipeline.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cmath>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace smart_cat {
namespace {

template <typename T>
class BoundedQueue {
public:
    explicit BoundedQueue(std::size_t capacity) : capacity_(std::max<std::size_t>(capacity, 1)) {}

    bool push(T value) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_ || values_.size() >= capacity_) return false;
        values_.push_back(std::move(value));
        condition_.notify_one();
        return true;
    }

    bool pop(T& value) {
        std::unique_lock<std::mutex> lock(mutex_);
        condition_.wait(lock, [this] { return closed_ || !values_.empty(); });
        if (values_.empty()) return false;
        value = std::move(values_.front());
        values_.pop_front();
        return true;
    }

    void close() {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
        condition_.notify_all();
    }

private:
    std::size_t capacity_;
    std::deque<T> values_;
    std::mutex mutex_;
    std::condition_variable condition_;
    bool closed_ = false;
};

enum class InternalEventKind { Weight, CaptureDone, InferenceDone, SpeechDone, WorkerError };

struct InternalEvent {
    InternalEventKind kind = InternalEventKind::Weight;
    WeightSample weight;
    std::uint64_t transaction_id = 0;
    std::uint64_t frame_sequence = 0;
    InferenceResult inference;
    bool success = true;
    std::string detail;
};

double range(const std::vector<double>& values) {
    if (values.empty()) return 0.0;
    const auto bounds = std::minmax_element(values.begin(), values.end());
    return *bounds.second - *bounds.first;
}

}  // namespace

const char* transaction_state_name(TransactionState state) noexcept {
    switch (state) {
    case TransactionState::IDLE: return "IDLE";
    case TransactionState::WAIT_STABLE: return "WAIT_STABLE";
    case TransactionState::CAPTURE: return "CAPTURE";
    case TransactionState::INFER: return "INFER";
    case TransactionState::SPEAK: return "SPEAK";
    case TransactionState::WAIT_REMOVE: return "WAIT_REMOVE";
    case TransactionState::ERROR: return "ERROR";
    }
    return "UNKNOWN";
}

struct TransactionPipeline::Impl {
    explicit Impl(TransactionPipelineConfig value,
                  CaptureHandler capture_handler,
                  InferenceHandler inference_handler,
                  SpeechHandler speech_handler,
                  PipelineEventSink sink)
        : config(std::move(value)), capture(std::move(capture_handler)),
          inference(std::move(inference_handler)), speech(std::move(speech_handler)),
          event_sink(std::move(sink)), events(config.queue_capacity), captures(config.queue_capacity),
          inferences(config.queue_capacity), speeches(config.queue_capacity) {}

    TransactionPipelineConfig config;
    CaptureHandler capture;
    InferenceHandler inference;
    SpeechHandler speech;
    PipelineEventSink event_sink;
    BoundedQueue<InternalEvent> events;
    BoundedQueue<CaptureRequest> captures;
    BoundedQueue<InferenceRequest> inferences;
    BoundedQueue<SpeechRequest> speeches;
    std::thread coordinator_thread;
    std::thread capture_thread;
    std::thread inference_thread;
    std::thread speech_thread;
    mutable std::mutex state_mutex;
    TransactionState state = TransactionState::IDLE;
    std::uint64_t transaction_id = 0;
    std::uint64_t next_transaction_id = 0;
    double stable_weight = 0.0;
    std::size_t empty_count = 0;
    std::vector<double> stable_window;
    std::uint64_t stable_since_ns = 0;
    std::atomic<bool> started{false};

    void set_state(TransactionState value, std::uint64_t id, const std::string& type,
                   const std::string& detail, std::optional<InferenceResult> inference = {}) {
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            state = value;
        }
        if (event_sink) event_sink({value, id, type, detail, std::move(inference)});
    }

    TransactionState read_state() const noexcept {
        std::lock_guard<std::mutex> lock(state_mutex);
        return state;
    }

    void post(InternalEvent event) {
        (void)events.push(std::move(event));
    }

    bool current(std::uint64_t id) const noexcept {
        std::lock_guard<std::mutex> lock(state_mutex);
        return id == transaction_id;
    }

    void handle_weight(const WeightSample& sample) {
        const auto current_state = read_state();
        if (!std::isfinite(sample.grams)) {
            set_state(TransactionState::ERROR, transaction_id, "weight_error", "non-finite weight");
            return;
        }
        if (current_state == TransactionState::IDLE) {
            if (sample.grams < config.trigger_threshold_g) return;
            transaction_id = ++next_transaction_id;
            stable_window.clear();
            stable_window.push_back(sample.grams);
            stable_since_ns = sample.timestamp_ns;
            stable_weight = sample.grams;
            empty_count = 0;
            set_state(TransactionState::WAIT_STABLE, transaction_id, "trigger", "weight threshold reached");
            return;
        }
        if (current_state == TransactionState::WAIT_REMOVE || current_state == TransactionState::ERROR) {
            if (sample.grams < config.empty_threshold_g) {
                ++empty_count;
                if (empty_count >= config.empty_samples) {
                    stable_window.clear();
                    stable_since_ns = 0;
                    empty_count = 0;
                    set_state(TransactionState::IDLE, transaction_id, "empty", "scale is empty");
                }
            } else {
                empty_count = 0;
            }
            return;
        }
        if (current_state == TransactionState::WAIT_STABLE) {
            if (sample.grams < config.empty_threshold_g) {
                stable_window.clear();
                stable_since_ns = 0;
                set_state(TransactionState::IDLE, transaction_id, "cancelled", "object removed before stable");
                return;
            }
            if (sample.grams < config.trigger_threshold_g) {
                stable_window.clear();
                stable_since_ns = sample.timestamp_ns;
                return;
            }
            stable_window.push_back(sample.grams);
            if (stable_window.size() > config.stable_samples) stable_window.erase(stable_window.begin());
            if (range(stable_window) > config.stable_delta_g) {
                stable_window.clear();
                stable_window.push_back(sample.grams);
                stable_since_ns = sample.timestamp_ns;
            }
            const auto stable_duration_ns = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(config.stable_duration).count());
            const bool duration_ready = stable_duration_ns == 0 ||
                (sample.timestamp_ns >= stable_since_ns &&
                 sample.timestamp_ns - stable_since_ns >= stable_duration_ns);
            if (stable_window.size() >= config.stable_samples &&
                range(stable_window) <= config.stable_delta_g && duration_ready) {
                stable_weight = 0.0;
                for (const auto value : stable_window) stable_weight += value;
                stable_weight /= stable_window.size();
                set_state(TransactionState::CAPTURE, transaction_id, "stable", "weight is stable");
                if (!captures.push({transaction_id, sample.timestamp_ns, stable_weight})) {
                    set_state(TransactionState::ERROR, transaction_id, "queue_full", "capture queue is full");
                }
            }
            return;
        }
        if (current_state == TransactionState::CAPTURE || current_state == TransactionState::INFER ||
            current_state == TransactionState::SPEAK) {
            if (std::abs(sample.grams - stable_weight) > config.guard_delta_g) {
                // Invalidate every pending capture/inference/speech result from the cancelled transaction.
                transaction_id = ++next_transaction_id;
                set_state(TransactionState::WAIT_REMOVE, transaction_id, "cancelled", "weight changed during transaction");
                empty_count = 0;
            }
        }
    }

    void handle_event(const InternalEvent& event) {
        if (event.kind == InternalEventKind::Weight) {
            handle_weight(event.weight);
            return;
        }
        if (!current(event.transaction_id)) {
            if (event_sink) event_sink({read_state(), event.transaction_id, "stale_result",
                                        "transaction ID is no longer current", {}});
            return;
        }
        const auto current_state = read_state();
        if (event.kind == InternalEventKind::CaptureDone) {
            if (current_state != TransactionState::CAPTURE) return;
            if (!event.success) {
                set_state(TransactionState::ERROR, event.transaction_id, "capture_error", event.detail);
                return;
            }
            set_state(TransactionState::INFER, event.transaction_id, "captured", "frame ready for inference");
            if (!inferences.push({event.transaction_id, event.frame_sequence})) {
                set_state(TransactionState::ERROR, event.transaction_id, "queue_full", "inference queue is full");
            }
        } else if (event.kind == InternalEventKind::InferenceDone) {
            if (current_state != TransactionState::INFER) return;
            if (!event.success) {
                set_state(TransactionState::ERROR, event.transaction_id, "inference_error", event.detail);
                return;
            }
            set_state(TransactionState::SPEAK, event.transaction_id, "inferred", event.inference.product_id,
                      event.inference);
            if (!speeches.push({event.transaction_id, event.inference.speech_text})) {
                set_state(TransactionState::ERROR, event.transaction_id, "queue_full", "speech queue is full");
            }
        } else if (event.kind == InternalEventKind::SpeechDone) {
            if (current_state != TransactionState::SPEAK) return;
            if (!event.success) {
                set_state(TransactionState::ERROR, event.transaction_id, "speech_error", event.detail);
                return;
            }
            empty_count = 0;
            set_state(TransactionState::WAIT_REMOVE, event.transaction_id, "completed", "waiting for object removal");
        } else if (event.kind == InternalEventKind::WorkerError) {
            set_state(TransactionState::ERROR, event.transaction_id, "worker_error", event.detail);
        }
    }

    void run_coordinator() {
        InternalEvent event;
        while (events.pop(event)) handle_event(event);
    }

    void run_capture() {
        CaptureRequest request;
        while (captures.pop(request)) {
            try {
                const auto sequence = capture ? capture(request) : std::nullopt;
                if (!sequence) post({InternalEventKind::CaptureDone, {}, request.transaction_id, 0, {}, false, "capture handler returned no frame"});
                else post({InternalEventKind::CaptureDone, {}, request.transaction_id, *sequence, {}, true, {}});
            } catch (const std::exception& error) {
                post({InternalEventKind::WorkerError, {}, request.transaction_id, 0, {}, false, error.what()});
            }
        }
    }

    void run_inference() {
        InferenceRequest request;
        while (inferences.pop(request)) {
            try {
                auto result = inference ? inference(request) : InferenceResult{};
                result.transaction_id = request.transaction_id;
                post({InternalEventKind::InferenceDone, {}, request.transaction_id, 0, std::move(result), true, {}});
            } catch (const std::exception& error) {
                post({InternalEventKind::WorkerError, {}, request.transaction_id, 0, {}, false, error.what()});
            }
        }
    }

    void run_speech() {
        SpeechRequest request;
        while (speeches.pop(request)) {
            try {
                if (speech) speech(request);
                post({InternalEventKind::SpeechDone, {}, request.transaction_id, 0, {}, true, {}});
            } catch (const std::exception& error) {
                post({InternalEventKind::WorkerError, {}, request.transaction_id, 0, {}, false, error.what()});
            }
        }
    }
};

TransactionPipeline::TransactionPipeline(TransactionPipelineConfig config,
                                         CaptureHandler capture,
                                         InferenceHandler inference,
                                         SpeechHandler speech,
                                         PipelineEventSink event_sink)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(capture), std::move(inference),
                                   std::move(speech), std::move(event_sink))) {}

TransactionPipeline::~TransactionPipeline() { stop(); }

void TransactionPipeline::start() {
    bool expected = false;
    if (!impl_->started.compare_exchange_strong(expected, true)) return;
    impl_->coordinator_thread = std::thread([this] { impl_->run_coordinator(); });
    impl_->capture_thread = std::thread([this] { impl_->run_capture(); });
    impl_->inference_thread = std::thread([this] { impl_->run_inference(); });
    impl_->speech_thread = std::thread([this] { impl_->run_speech(); });
}

void TransactionPipeline::stop() noexcept {
    bool expected = true;
    if (!impl_->started.compare_exchange_strong(expected, false)) return;
    impl_->captures.close();
    impl_->inferences.close();
    impl_->speeches.close();
    if (impl_->capture_thread.joinable()) impl_->capture_thread.join();
    if (impl_->inference_thread.joinable()) impl_->inference_thread.join();
    if (impl_->speech_thread.joinable()) impl_->speech_thread.join();
    impl_->events.close();
    if (impl_->coordinator_thread.joinable()) impl_->coordinator_thread.join();
}

bool TransactionPipeline::submit_weight(WeightSample sample) {
    if (!impl_->started.load()) return false;
    InternalEvent event{};
    event.kind = InternalEventKind::Weight;
    event.weight = sample;
    return impl_->events.push(std::move(event));
}

TransactionState TransactionPipeline::state() const noexcept { return impl_->read_state(); }

std::uint64_t TransactionPipeline::current_transaction_id() const noexcept {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    return impl_->transaction_id;
}

}  // namespace smart_cat
