#include "smart_cat/v4l2_camera.hpp"

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace {

#define CHECK(expr) do { if (!(expr)) throw std::logic_error(#expr); } while (false)

// Back the driver's two buffers with a real file. Only poll and ioctl are simulated.
struct Driver {
    int fd = -1;
    unsigned page = static_cast<unsigned>(::sysconf(_SC_PAGESIZE));
    std::array<bool, 2> queued{};
    unsigned sequence = 0;
    unsigned starts = 0, stops = 0;
    bool disconnected = false, metadata_only = false, fail_second = false;
    bool timeout = false, interrupted = false, again = false;
    bool oversized = false, bad_index = false, fail_requeue = false;
    bool unknown_clock = false, drop_first_two = false;
} driver;

int fail(int code) {
    errno = code;
    return -1;
}

template<class Fn>
void expect_error(Fn fn, const std::string& part) {
    try {
        fn();
    } catch (const std::runtime_error& error) {
        CHECK(std::string(error.what()).find(part) != std::string::npos);
        return;
    }
    throw std::logic_error("expected failure: " + part);
}

void check_released(const std::string& path) {
    CHECK(driver.fd >= 0 && ::fcntl(driver.fd, F_GETFD) == -1 && errno == EBADF);
    CHECK(driver.starts == driver.stops);
    std::ifstream maps("/proc/self/maps");
    CHECK(maps.good());
    std::string line;
    while (std::getline(maps, line)) CHECK(line.find(path) == std::string::npos);
}

}  // namespace

extern "C" int __wrap_poll(pollfd* fds, nfds_t count, int timeout) {
    CHECK(count == 1 && fds[0].fd == driver.fd && timeout > 0);
    if (driver.interrupted) {
        driver.interrupted = false;
        return fail(EINTR);
    }
    if (driver.timeout) return 0;
    fds[0].revents = driver.disconnected ? POLLHUP : POLLIN;
    return 1;
}

extern "C" int __wrap_ioctl(int fd, unsigned long op, ...) {
    va_list args;
    va_start(args, op);
    auto* arg = va_arg(args, void*);
    va_end(args);
    auto& d = driver;
    if (op == VIDIOC_QUERYCAP) {
        d.fd = fd;
        d.queued = {};
        d.sequence = 0;
        if (d.disconnected) return fail(ENODEV);
        auto& caps = *static_cast<v4l2_capability*>(arg);
        caps.capabilities = V4L2_CAP_DEVICE_CAPS | V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING;
        caps.device_caps = d.metadata_only ? V4L2_CAP_META_CAPTURE : caps.capabilities;
        return 0;
    }
    CHECK(fd == d.fd);
    switch (op) {
    case VIDIOC_S_FMT: {
        auto& pix = static_cast<v4l2_format*>(arg)->fmt.pix;
        CHECK(pix.pixelformat == V4L2_PIX_FMT_MJPEG || pix.pixelformat == V4L2_PIX_FMT_YUYV);
        pix.width = 320;
        pix.height = 240;
        return 0;
    }
    case VIDIOC_REQBUFS:
        static_cast<v4l2_requestbuffers*>(arg)->count = d.queued.size();
        return 0;
    case VIDIOC_QUERYBUF: {
        auto& buf = *static_cast<v4l2_buffer*>(arg);
        if (d.fail_second && buf.index == 1) return fail(EIO);
        buf.length = d.page;
        buf.m.offset = buf.index * d.page;
        return 0;
    }
    case VIDIOC_QBUF: {
        const auto index = static_cast<v4l2_buffer*>(arg)->index;
        if (d.fail_requeue && d.sequence) return fail(EIO);
        CHECK(!d.queued.at(index));
        d.queued[index] = true;
        return 0;
    }
    case VIDIOC_STREAMON:
        CHECK(d.queued[0] && d.queued[1]);
        ++d.starts;
        return 0;
    case VIDIOC_STREAMOFF:
        ++d.stops;
        return 0;
    case VIDIOC_DQBUF: {
        if (d.again) {
            d.again = false;
            return fail(EAGAIN);
        }
        auto& buf = *static_cast<v4l2_buffer*>(arg);
        buf.sequence = d.sequence++;
        buf.index = buf.sequence % d.queued.size();
        CHECK(d.queued[buf.index]);
        d.queued[buf.index] = false;
        buf.timestamp.tv_sec = 1;
        buf.timestamp.tv_usec = buf.sequence % 1000000;
        buf.flags = d.unknown_clock ? 0 : V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
        buf.bytesused = d.oversized ? d.page + 1 : 1;
        if (d.drop_first_two && buf.sequence == 0) buf.bytesused = 0;
        if (d.drop_first_two && buf.sequence == 1) buf.flags |= V4L2_BUF_FLAG_ERROR;
        const auto byte = static_cast<unsigned char>(buf.sequence);
        CHECK(::pwrite(fd, &byte, 1, buf.index * d.page) == 1);
        if (d.bad_index) buf.index = 99;
        return 0;
    }
    default:
        return fail(ENOTTY);
    }
}

namespace {

void run(const std::string& scenario, smart_cat::CameraConfig config) {
    auto& d = driver;
    if (scenario == "cleanup") config.pixel_format = "YUYV";
    smart_cat::V4L2Camera camera(config);
    if (scenario == "cleanup") {
        d.metadata_only = true;
        expect_error([&]{ camera.open(); }, "single-plane");
        check_released(config.device);
        d.metadata_only = false;
        d.fail_second = true;
        expect_error([&]{ camera.open(); }, "VIDIOC_QUERYBUF");
        check_released(config.device);
        d.fail_second = false;
        for (int i = 0; i < 100; ++i) {
            camera.open();
            CHECK(camera.read_frame().pixel_format == "YUYV");
            camera.close();
            camera.close();
            check_released(config.device);
        }
        return;
    }
    camera.open();
    CHECK(camera.is_open());
    auto read = [&]{ return camera.read_frame(); };
    if (scenario == "capture") {
        d.interrupted = d.again = true;
        const auto first = read();
        CHECK(first.width == 320 && first.height == 240 && first.pixel_format == "MJPG");
        for (unsigned i = 1; i < 1000; ++i) {
            const auto frame = read();
            CHECK(frame.sequence == i && frame.timestamp_ns == 1000000000ULL + i * 1000ULL);
            CHECK(frame.data.size() == 1 && frame.data.front() == static_cast<unsigned char>(i));
        }
        CHECK(first.data.at(0) == 0 && d.queued[0] && d.queued[1]);
    } else if (scenario == "freshness") {
        d.drop_first_two = true;
        CHECK(read().sequence == 2);
        const auto frame = camera.read_frame_after(1000004000ULL);
        CHECK(frame.sequence == 5 && frame.timestamp_monotonic);
        d.unknown_clock = true;
        CHECK(!read().timestamp_monotonic);
        expect_error([&]{ camera.read_frame_after(1); }, "CLOCK_MONOTONIC");
    } else if (scenario == "timeout") {
        d.timeout = true;
        expect_error(read, "timed out");
        d.timeout = false;
        expect_error([&]{ camera.read_frame_after(3000000000ULL); }, "timed out");
        CHECK(camera.is_open() && d.queued[0] && d.queued[1]);
        CHECK(!read().data.empty());
    } else if (scenario == "reconnect") {
        read();
        d.disconnected = true;
        expect_error(read, "disconnected");
        CHECK(!camera.is_open());
        check_released(config.device);
        expect_error([&]{ camera.reopen(); }, "VIDIOC_QUERYCAP");
        check_released(config.device);
        d.disconnected = false;
        camera.reopen();
        CHECK(read().sequence == 0);
    } else if (scenario == "malformed") {
        d.oversized = true;
        expect_error(read, "bytesused");
        check_released(config.device);
        d.oversized = false;
        camera.reopen();
        d.bad_index = true;
        expect_error(read, "invalid buffer index");
        check_released(config.device);
        d.bad_index = false;
        camera.reopen();
        d.fail_requeue = true;
        expect_error(read, "VIDIOC_QBUF");
    } else {
        throw std::logic_error("unknown scenario");
    }
}

}  // namespace

int main(int argc, char** argv) {
    char path[] = "/tmp/smart-cat-camera-XXXXXX";
    const int fd = ::mkstemp(path);
    if (fd < 0) return 1;
    const int result = ::ftruncate(fd, driver.page * driver.queued.size());
    ::close(fd);
    try {
        CHECK(result == 0 && argc == 2);
        smart_cat::CameraConfig config;
        config.device = path;
        config.read_timeout_ms = 50;
        run(argv[1], config);
        check_released(path);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        ::unlink(path);
        return 1;
    }
    return ::unlink(path) == 0 ? 0 : 1;
}
