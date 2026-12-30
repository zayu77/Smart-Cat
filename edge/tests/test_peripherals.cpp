#include "smart_cat/hx711.hpp"
#include "smart_cat/syn6288.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <vector>

int main() {
    assert(smart_cat::decode_hx711_value(0x007fffffU) == 8388607);
    assert(smart_cat::decode_hx711_value(0x00800000U) == -8388608);
    assert(smart_cat::decode_hx711_value(0x00ffffffU) == -1);

    const std::vector<std::int32_t> samples = {100, 102, 99, 10000, 101};
    assert(std::fabs(smart_cat::filter_hx711_raw(samples, 10.0) - 100.5) < 0.001);
    smart_cat::Hx711Config calibration;
    calibration.offset = 100.0;
    calibration.scale = 2.0;
    assert(std::fabs(smart_cat::hx711_grams_from_raw(200.0, calibration) - 50.0) < 0.001);

    smart_cat::Syn6288Config config;
    config.encoding = smart_cat::Syn6288Encoding::GB2312;
    config.music = 2;
    const auto frame = smart_cat::build_syn6288_frame("Hi", config);
    assert(frame.size() == 8);
    assert(frame[0] == 0xfd && frame[1] == 0 && frame[2] == 5);
    assert(frame[3] == 0x01 && frame[4] == 0x21);
    assert(frame[5] == 'H' && frame[6] == 'i');
    assert(frame[7] == smart_cat::syn6288_xor_checksum(
        std::vector<std::uint8_t>(frame.begin(), frame.end() - 1)));

    config.volume = 3;
    config.music_volume = 0;
    config.speed = 5;
    const auto tagged = smart_cat::syn6288_with_control_tags("Hi", 3, 0, 5);
    assert(tagged == "[v3][m0][t5]Hi");
    const auto unicode = smart_cat::parse_syn6288_encoding("unicode");
    assert(smart_cat::syn6288_encoding_name(unicode) == "unicode");
    return 0;
}
