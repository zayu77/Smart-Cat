#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace smart_cat {

struct CameraConfig {
    std::string device = "/dev/video0";
    std::uint32_t width = 640;
    std::uint32_t height = 480;
    std::string pixel_format = "MJPG";
    std::uint32_t buffer_count = 4;
    int read_timeout_ms = 2000;
};

struct CameraFrame {
    std::vector<std::uint8_t> data;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::string pixel_format;
    std::uint32_t sequence = 0;
    std::uint64_t timestamp_ns = 0;
    bool timestamp_monotonic = false;
};

bool validate_camera_config(const CameraConfig& config, std::string& error);

class V4L2Camera {
public:
    explicit V4L2Camera(CameraConfig config);
    ~V4L2Camera();

    V4L2Camera(const V4L2Camera&) = delete;
    V4L2Camera& operator=(const V4L2Camera&) = delete;

    void open();
    void close() noexcept;
    void reopen();
    bool is_open() const noexcept;
    const CameraConfig& config() const noexcept;
    CameraFrame read_frame();
    // Only accept driver timestamps strictly after the CLOCK_MONOTONIC cutoff.
    CameraFrame read_frame_after(std::uint64_t cutoff_ns);

private:
    CameraFrame read_next(const std::uint64_t* cutoff_ns);
    struct MappedBuffer {
        void* address;
        std::size_t length;
    };
    std::vector<MappedBuffer> buffers_;
    std::uint32_t actual_width_ = 0;
    std::uint32_t actual_height_ = 0;
    std::string actual_format_;
    CameraConfig config_;
    int handle_ = -1;
    bool streaming_ = false;
};

}  // namespace smart_cat
