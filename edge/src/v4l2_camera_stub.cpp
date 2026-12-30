#include "smart_cat/v4l2_camera.hpp"

#include <stdexcept>
#include <utility>

namespace smart_cat {

bool validate_camera_config(const CameraConfig& config, std::string& error) {
    if (config.device.empty()) {
        error = "camera device is empty";
        return false;
    }
    if (config.width == 0 || config.height == 0) {
        error = "camera width and height must be positive";
        return false;
    }
    if (config.pixel_format != "MJPG" && config.pixel_format != "YUYV") {
        error = "camera pixel format must be MJPG or YUYV";
        return false;
    }
    if (config.buffer_count < 2) {
        error = "camera buffer_count must be at least 2";
        return false;
    }
    if (config.read_timeout_ms <= 0) {
        error = "camera read_timeout_ms must be positive";
        return false;
    }
    return true;
}

V4L2Camera::V4L2Camera(CameraConfig config) : config_(std::move(config)) {}
V4L2Camera::~V4L2Camera() { close(); }

void V4L2Camera::open() {
    std::string error;
    if (!validate_camera_config(config_, error)) {
        throw std::invalid_argument(error);
    }
    throw std::runtime_error("V4L2 camera is only available on Linux");
}

void V4L2Camera::close() noexcept { handle_ = -1; streaming_ = false; }
void V4L2Camera::reopen() { close(); open(); }
bool V4L2Camera::is_open() const noexcept { return false; }
const CameraConfig& V4L2Camera::config() const noexcept { return config_; }
CameraFrame V4L2Camera::read_frame() {
    throw std::runtime_error("V4L2 camera is only available on Linux");
}
CameraFrame V4L2Camera::read_frame_after(std::uint64_t) {
    return read_frame();
}

}  // namespace smart_cat
