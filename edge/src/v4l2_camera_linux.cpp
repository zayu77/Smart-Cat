#include "smart_cat/v4l2_camera.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

namespace smart_cat {
namespace {

std::string system_error(const std::string& operation) {
    return operation + ": " + std::strerror(errno);
}

int xioctl(int handle, unsigned long request, void* argument) {
    int result;
    do {
        result = ::ioctl(handle, request, argument);
    } while (result == -1 && errno == EINTR);
    return result;
}

std::uint32_t fourcc(const std::string& value) {
    if (value == "MJPG") {
        return V4L2_PIX_FMT_MJPEG;
    }
    if (value == "YUYV") {
        return V4L2_PIX_FMT_YUYV;
    }
    return 0;
}

std::string fourcc_name(std::uint32_t value) {
    std::string result(4, '\0');
    result[0] = static_cast<char>(value & 0xffU);
    result[1] = static_cast<char>((value >> 8U) & 0xffU);
    result[2] = static_cast<char>((value >> 16U) & 0xffU);
    result[3] = static_cast<char>((value >> 24U) & 0xffU);
    return result;
}

}  // namespace

bool validate_camera_config(const CameraConfig& config, std::string& error) {
    if (config.device.empty()) {
        error = "camera device is empty";
        return false;
    }
    if (config.width == 0 || config.height == 0) {
        error = "camera width and height must be positive";
        return false;
    }
    if (fourcc(config.pixel_format) == 0) {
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
    close();
    std::string error;
    if (!validate_camera_config(config_, error)) {
        throw std::invalid_argument(error);
    }

    handle_ = ::open(config_.device.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (handle_ < 0) {
        throw std::runtime_error(system_error("open " + config_.device));
    }

    try {
        v4l2_capability capability{};
        if (xioctl(handle_, VIDIOC_QUERYCAP, &capability) < 0) {
            throw std::runtime_error(system_error("VIDIOC_QUERYCAP"));
        }
        const auto caps = (capability.capabilities & V4L2_CAP_DEVICE_CAPS)
            ? capability.device_caps : capability.capabilities;
        if (!(caps & V4L2_CAP_VIDEO_CAPTURE)) {
            throw std::runtime_error("camera does not support single-plane video capture");
        }
        if (!(caps & V4L2_CAP_STREAMING)) {
            throw std::runtime_error("camera does not support streaming I/O");
        }

        v4l2_format format{};
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        format.fmt.pix.width = config_.width;
        format.fmt.pix.height = config_.height;
        format.fmt.pix.pixelformat = fourcc(config_.pixel_format);
        format.fmt.pix.field = V4L2_FIELD_ANY;
        if (xioctl(handle_, VIDIOC_S_FMT, &format) < 0) {
            throw std::runtime_error(system_error("VIDIOC_S_FMT"));
        }

        actual_width_ = format.fmt.pix.width;
        actual_height_ = format.fmt.pix.height;
        actual_format_ = fourcc_name(format.fmt.pix.pixelformat);
        if (!actual_width_ || !actual_height_ || !fourcc(actual_format_)) {
            throw std::runtime_error("unsupported camera format: " + actual_format_);
        }

        v4l2_requestbuffers request{};
        request.count = config_.buffer_count;
        request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        request.memory = V4L2_MEMORY_MMAP;
        if (xioctl(handle_, VIDIOC_REQBUFS, &request) < 0) {
            throw std::runtime_error(system_error("VIDIOC_REQBUFS"));
        }
        if (request.count < 2) {
            throw std::runtime_error("camera returned fewer than two mmap buffers");
        }
        buffers_.reserve(request.count);

        for (std::uint32_t index = 0; index < request.count; ++index) {
            v4l2_buffer buffer{};
            buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buffer.memory = V4L2_MEMORY_MMAP;
            buffer.index = index;
            if (xioctl(handle_, VIDIOC_QUERYBUF, &buffer) < 0) {
                throw std::runtime_error(system_error("VIDIOC_QUERYBUF"));
            }
            void* address = ::mmap(nullptr, buffer.length, PROT_READ | PROT_WRITE,
                                   MAP_SHARED, handle_, buffer.m.offset);
            if (address == MAP_FAILED) {
                throw std::runtime_error(system_error("mmap camera buffer"));
            }
            buffers_.push_back({address, buffer.length});
            if (xioctl(handle_, VIDIOC_QBUF, &buffer) < 0) {
                throw std::runtime_error(system_error("VIDIOC_QBUF"));
            }
        }

        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(handle_, VIDIOC_STREAMON, &type) < 0) {
            throw std::runtime_error(system_error("VIDIOC_STREAMON"));
        }
        streaming_ = true;
    } catch (...) {
        close();
        throw;
    }
}

void V4L2Camera::close() noexcept {
    if (handle_ >= 0 && streaming_) {
        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        (void)xioctl(handle_, VIDIOC_STREAMOFF, &type);
    }
    for (const auto& buffer : buffers_) {
        (void)::munmap(buffer.address, buffer.length);
    }
    buffers_.clear();
    if (handle_ >= 0) {
        (void)::close(handle_);
    }
    handle_ = -1;
    streaming_ = false;
}

void V4L2Camera::reopen() {
    open();
}

bool V4L2Camera::is_open() const noexcept { return handle_ >= 0 && streaming_; }
const CameraConfig& V4L2Camera::config() const noexcept { return config_; }

CameraFrame V4L2Camera::read_frame() {
    return read_next(nullptr);
}

CameraFrame V4L2Camera::read_frame_after(std::uint64_t cutoff_ns) {
    return read_next(&cutoff_ns);
}

CameraFrame V4L2Camera::read_next(const std::uint64_t* cutoff_ns) {
    if (!is_open()) {
        throw std::runtime_error("camera is not streaming");
    }
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + milliseconds(config_.read_timeout_ms);
    while (true) {
        const auto remaining = ceil<milliseconds>(deadline - steady_clock::now()).count();
        pollfd descriptor{handle_, POLLIN, 0};
        const int result = remaining > 0 ? ::poll(&descriptor, 1, static_cast<int>(remaining)) : 0;
        if (result == 0) {
            throw std::runtime_error("camera frame read timed out");
        }
        if (result < 0 && errno == EINTR) continue;
        if (result < 0 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            const auto message = result < 0 ? system_error("poll camera") : "camera stream disconnected";
            close();
            throw std::runtime_error(message);
        }

        v4l2_buffer buffer{};
        buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buffer.memory = V4L2_MEMORY_MMAP;
        if (::ioctl(handle_, VIDIOC_DQBUF, &buffer) < 0) {
            if (errno == EAGAIN || errno == EINTR) continue;
            const auto message = system_error("VIDIOC_DQBUF");
            close();
            throw std::runtime_error(message);
        }

        // Every dequeued buffer must be returned or the stream torn down.
        try {
            if (buffer.index >= buffers_.size()) {
                throw std::runtime_error("camera returned an invalid buffer index");
            }
            const auto& mapped = buffers_[buffer.index];
            if (buffer.bytesused > mapped.length) {
                throw std::runtime_error("camera reported bytesused larger than mapped buffer");
            }
            CameraFrame frame;
            frame.timestamp_monotonic =
                (buffer.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
            const bool valid = buffer.bytesused && !(buffer.flags & V4L2_BUF_FLAG_ERROR);
            if (valid && cutoff_ns && !frame.timestamp_monotonic) {
                throw std::runtime_error("fresh frame requires a CLOCK_MONOTONIC timestamp");
            }
            if (buffer.timestamp.tv_sec >= 0 && buffer.timestamp.tv_usec >= 0 &&
                buffer.timestamp.tv_usec < 1000000) {
                frame.timestamp_ns = static_cast<std::uint64_t>(buffer.timestamp.tv_sec) * 1000000000ULL
                                   + static_cast<std::uint64_t>(buffer.timestamp.tv_usec) * 1000ULL;
            }
            const bool accept = valid && (!cutoff_ns || frame.timestamp_ns > *cutoff_ns);
            if (accept) {
                frame.data.resize(buffer.bytesused);
                std::memcpy(frame.data.data(), mapped.address, buffer.bytesused);
                frame.width = actual_width_;
                frame.height = actual_height_;
                frame.pixel_format = actual_format_;
                frame.sequence = buffer.sequence;
            }
            if (xioctl(handle_, VIDIOC_QBUF, &buffer) < 0) {
                throw std::runtime_error(system_error("VIDIOC_QBUF after read"));
            }
            if (accept) return frame;
        } catch (...) {
            close();
            throw;
        }
    }
}

}  // namespace smart_cat
