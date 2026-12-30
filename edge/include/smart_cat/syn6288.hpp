#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace smart_cat {

enum class Syn6288Encoding { GB2312, GBK, BIG5, UNICODE };

struct Syn6288Config {
    std::string port = "/dev/ttyS1";
    int baudrate = 9600;
    Syn6288Encoding encoding = Syn6288Encoding::GB2312;
    int music = 0;
    int volume = -1;
    int music_volume = -1;
    int speed = -1;
    bool checksum = true;
    int timeout_ms = 1000;
};

Syn6288Encoding parse_syn6288_encoding(const std::string& name);
std::string syn6288_encoding_name(Syn6288Encoding encoding);
std::uint8_t syn6288_xor_checksum(const std::vector<std::uint8_t>& bytes);
std::string syn6288_with_control_tags(const std::string& text, int volume,
                                      int music_volume, int speed);
std::vector<std::uint8_t> build_syn6288_frame(const std::string& text,
                                              const Syn6288Config& config);

class Syn6288Uart {
public:
    explicit Syn6288Uart(Syn6288Config config);
    ~Syn6288Uart();

    Syn6288Uart(const Syn6288Uart&) = delete;
    Syn6288Uart& operator=(const Syn6288Uart&) = delete;

    void open();
    void close() noexcept;
    bool is_open() const noexcept;
    const Syn6288Config& config() const noexcept;
    std::vector<std::uint8_t> speak(const std::string& text, bool read_response = false,
                                    int response_wait_ms = 100);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace smart_cat
