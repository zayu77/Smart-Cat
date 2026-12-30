#include "smart_cat/syn6288.hpp"

#include <algorithm>
#include <codecvt>
#include <locale>
#include <stdexcept>

#ifdef __linux__
#include <cerrno>
#include <cstring>
#include <iconv.h>
#endif

namespace smart_cat {
namespace {

std::vector<std::uint8_t> encode_text(const std::string& text, Syn6288Encoding encoding) {
    if (encoding == Syn6288Encoding::UNICODE) {
        std::wstring_convert<std::codecvt_utf8_utf16<char16_t>, char16_t> converter;
        const auto utf16 = converter.from_bytes(text);
        std::vector<std::uint8_t> bytes;
        bytes.reserve(utf16.size() * 2U);
        for (const auto value : utf16) {
            bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
            bytes.push_back(static_cast<std::uint8_t>(value & 0xffU));
        }
        return bytes;
    }
#ifdef __linux__
    const char* target = encoding == Syn6288Encoding::BIG5 ? "BIG5" : "GB18030";
    iconv_t converter = iconv_open(target, "UTF-8");
    if (converter == reinterpret_cast<iconv_t>(-1)) {
        throw std::runtime_error("iconv cannot open text encoding");
    }
    std::vector<std::uint8_t> output(std::max<std::size_t>(text.size() * 2U + 16U, 32U));
    char* input = const_cast<char*>(text.data());
    std::size_t input_left = text.size();
    char* destination = reinterpret_cast<char*>(output.data());
    std::size_t output_left = output.size();
    while (input_left > 0) {
        const auto result = iconv(converter, &input, &input_left, &destination, &output_left);
        if (result != static_cast<std::size_t>(-1)) break;
        if (errno != E2BIG) {
            iconv_close(converter);
            throw std::runtime_error(std::string("cannot encode SYN6288 text: ") + std::strerror(errno));
        }
        const auto used = output.size() - output_left;
        output.resize(output.size() * 2U);
        destination = reinterpret_cast<char*>(output.data() + used);
        output_left = output.size() - used;
    }
    const auto used = output.size() - output_left;
    output.resize(used);
    iconv_close(converter);
    return output;
#else
    for (const auto value : text) {
        if (static_cast<unsigned char>(value) >= 0x80U) {
            throw std::runtime_error("GB2312/GBK/BIG5 encoding requires Linux iconv");
        }
    }
    return std::vector<std::uint8_t>(text.begin(), text.end());
#endif
}

std::uint8_t encoding_flag(Syn6288Encoding encoding) {
    if (encoding == Syn6288Encoding::GB2312 || encoding == Syn6288Encoding::GBK) return 0x01;
    if (encoding == Syn6288Encoding::BIG5) return 0x02;
    return 0x03;
}

void check_range(const char* name, int value, int low, int high, bool optional) {
    if (optional && value < 0) return;
    if (value < low || value > high) {
        throw std::invalid_argument(std::string("SYN6288 ") + name + " is out of range");
    }
}

}  // namespace

Syn6288Encoding parse_syn6288_encoding(const std::string& name) {
    if (name == "gb2312") return Syn6288Encoding::GB2312;
    if (name == "gbk") return Syn6288Encoding::GBK;
    if (name == "big5") return Syn6288Encoding::BIG5;
    if (name == "unicode") return Syn6288Encoding::UNICODE;
    throw std::invalid_argument("unsupported SYN6288 encoding: " + name);
}

std::string syn6288_encoding_name(Syn6288Encoding encoding) {
    switch (encoding) {
    case Syn6288Encoding::GB2312: return "gb2312";
    case Syn6288Encoding::GBK: return "gbk";
    case Syn6288Encoding::BIG5: return "big5";
    case Syn6288Encoding::UNICODE: return "unicode";
    }
    throw std::invalid_argument("unknown SYN6288 encoding");
}

std::uint8_t syn6288_xor_checksum(const std::vector<std::uint8_t>& bytes) {
    std::uint8_t result = 0;
    for (const auto value : bytes) result ^= value;
    return result;
}

std::string syn6288_with_control_tags(const std::string& text, int volume,
                                      int music_volume, int speed) {
    check_range("volume", volume, 0, 16, true);
    check_range("music volume", music_volume, 0, 16, true);
    check_range("speed", speed, 0, 5, true);
    std::string result;
    if (volume >= 0) result += "[v" + std::to_string(volume) + "]";
    if (music_volume >= 0) result += "[m" + std::to_string(music_volume) + "]";
    if (speed >= 0) result += "[t" + std::to_string(speed) + "]";
    return result + text;
}

std::vector<std::uint8_t> build_syn6288_frame(const std::string& text,
                                              const Syn6288Config& config) {
    check_range("music", config.music, 0, 15, false);
    const auto tagged = syn6288_with_control_tags(text, config.volume, config.music_volume, config.speed);
    const auto encoded = encode_text(tagged, config.encoding);
    const std::size_t payload_size = 2U + encoded.size() + (config.checksum ? 1U : 0U);
    if (payload_size > 0xffffU) throw std::invalid_argument("SYN6288 frame is too long");
    std::vector<std::uint8_t> frame;
    frame.reserve(5U + encoded.size() + (config.checksum ? 1U : 0U));
    frame.push_back(0xfdU);
    frame.push_back(static_cast<std::uint8_t>((payload_size >> 8U) & 0xffU));
    frame.push_back(static_cast<std::uint8_t>(payload_size & 0xffU));
    frame.push_back(0x01U);
    frame.push_back(static_cast<std::uint8_t>(encoding_flag(config.encoding) | (config.music << 4U)));
    frame.insert(frame.end(), encoded.begin(), encoded.end());
    if (config.checksum) frame.push_back(syn6288_xor_checksum(frame));
    return frame;
}

}  // namespace smart_cat
