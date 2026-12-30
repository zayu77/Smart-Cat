#include "smart_cat/transaction_pipeline.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

bool wait_for_state(smart_cat::TransactionPipeline& pipeline,
                    smart_cat::TransactionState expected,
                    std::chrono::milliseconds timeout = std::chrono::milliseconds(1000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pipeline.state() == expected) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return pipeline.state() == expected;
}

}  // namespace

int main() {
    smart_cat::TransactionPipelineConfig config;
    config.trigger_threshold_g = 20.0;
    config.empty_threshold_g = 5.0;
    config.stable_delta_g = 2.0;
    config.guard_delta_g = 10.0;
    config.stable_samples = 3;
    config.stable_duration = std::chrono::milliseconds(0);
    config.empty_samples = 2;

    std::atomic<int> captures{0};
    std::atomic<int> inferences{0};
    std::atomic<int> speeches{0};
    std::mutex events_mutex;
    std::vector<smart_cat::PipelineEvent> events;
    smart_cat::TransactionPipeline pipeline(
        config,
        [&](const smart_cat::CaptureRequest& request) -> std::optional<std::uint64_t> {
            ++captures;
            assert(request.transaction_id != 0);
            return 42;
        },
        [&](const smart_cat::InferenceRequest& request) {
            ++inferences;
            smart_cat::InferenceResult result;
            result.product_id = "apple";
            result.confidence = 0.95;
            result.speech_text = "apple";
            assert(request.frame_sequence == 42);
            return result;
        },
        [&](const smart_cat::SpeechRequest& request) {
            ++speeches;
            assert(request.text == "apple");
        },
        [&](const smart_cat::PipelineEvent& event) {
            std::lock_guard<std::mutex> lock(events_mutex);
            events.push_back(event);
        });
    pipeline.start();
    assert(pipeline.submit_weight({1, 100.0, 0.0}));
    assert(pipeline.submit_weight({2, 101.0, 0.0}));
    assert(pipeline.submit_weight({3, 100.0, 0.0}));
    assert(wait_for_state(pipeline, smart_cat::TransactionState::WAIT_REMOVE));
    assert(captures == 1 && inferences == 1 && speeches == 1);
    {
        std::lock_guard<std::mutex> lock(events_mutex);
        bool found_inference = false;
        for (const auto& event : events) {
            if (event.type == "inferred") {
                assert(event.inference.has_value());
                assert(event.inference->product_id == "apple");
                found_inference = true;
            }
        }
        assert(found_inference);
    }
    const auto completed_id = pipeline.current_transaction_id();
    assert(completed_id != 0);
    assert(pipeline.submit_weight({4, 0.0, 0.0}));
    assert(pipeline.submit_weight({5, 0.0, 0.0}));
    assert(wait_for_state(pipeline, smart_cat::TransactionState::IDLE));
    pipeline.stop();

    std::atomic<bool> capture_started{false};
    std::atomic<bool> release_capture{false};
    std::mutex stale_mutex;
    std::vector<smart_cat::PipelineEvent> stale_events;
    smart_cat::TransactionPipeline stale_pipeline(
        config,
        [&](const smart_cat::CaptureRequest&) -> std::optional<std::uint64_t> {
            capture_started = true;
            while (!release_capture) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            return 7;
        },
        [](const smart_cat::InferenceRequest&) { return smart_cat::InferenceResult{}; },
        [](const smart_cat::SpeechRequest&) {},
        [&](const smart_cat::PipelineEvent& event) {
            std::lock_guard<std::mutex> lock(stale_mutex);
            stale_events.push_back(event);
        });
    stale_pipeline.start();
    stale_pipeline.submit_weight({1, 100.0, 0.0});
    stale_pipeline.submit_weight({2, 100.0, 0.0});
    stale_pipeline.submit_weight({3, 100.0, 0.0});
    assert(wait_for_state(stale_pipeline, smart_cat::TransactionState::CAPTURE));
    while (!capture_started) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    stale_pipeline.submit_weight({4, 200.0, 0.0});
    assert(wait_for_state(stale_pipeline, smart_cat::TransactionState::WAIT_REMOVE));
    release_capture = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    {
        std::lock_guard<std::mutex> lock(stale_mutex);
        bool found = false;
        for (const auto& event : stale_events) found = found || event.type == "stale_result";
        assert(found);
    }
    stale_pipeline.stop();
    return 0;
}
