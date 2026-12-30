#pragma once

#include "smart_cat/hx711.hpp"

#include <cstdint>
#include <iosfwd>
#include <string>

namespace smart_cat {

struct HardwareTransactionConfig {
    std::string model_path = "models/yolo_product_detector.rknn";
    std::string camera_device = "/dev/video0";
    std::uint32_t camera_width = 640;
    std::uint32_t camera_height = 480;
    std::string camera_format = "MJPG";
    std::string uart_port = "/dev/ttyS10";
    int uart_baudrate = 9600;
    std::string uart_encoding = "gb2312";
    Hx711Config hx711;
    float confidence_threshold = 0.35F;
    double trigger_threshold_g = 20.0;
    double empty_threshold_g = 5.0;
    double stable_delta_g = 2.0;
    double guard_delta_g = 20.0;
    std::size_t stable_samples = 3;
    int stable_duration_ms = 800;
    std::size_t empty_samples = 3;
    int max_wait_seconds = 180;
    int target_transactions = 1;
    int inference_delay_ms = 0;
    // When set, completed transactions are committed to SQLite and an outbox
    // message is created for later MQTT publication.
    std::string database_path;
    std::string mqtt_topic = "smart-cat/transactions";
};

int run_hardware_transaction_once(const HardwareTransactionConfig& config, std::ostream& output);

}  // namespace smart_cat
