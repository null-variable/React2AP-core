#include "resources/impulse.h"

#include <cmath>
#include <complex>
#include <cstring>
#include <limits>
#include <numbers>

#include "doctest/doctest.h"

using namespace react2ap;

namespace {

struct Bytes {
    std::vector<std::byte> data;

    void text(const char* s) {
        for (; *s; ++s) data.push_back(static_cast<std::byte>(*s));
    }
    void little(uint32_t value, int size) {
        for (int i = 0; i < size; ++i) data.push_back(static_cast<std::byte>(value >> (8 * i)));
    }
    void big(uint32_t value, int size) {
        for (int i = size - 1; i >= 0; --i) data.push_back(static_cast<std::byte>(value >> (8 * i)));
    }
};

// 32-bit float samples, interleaved.
Bytes wav(const std::vector<float>& samples, uint32_t channels, uint32_t sampleRate) {
    const auto size = static_cast<uint32_t>(samples.size() * 4);
    Bytes b;
    b.text("RIFF");
    b.little(36 + size, 4);
    b.text("WAVEfmt ");
    b.little(16, 4);
    b.little(3, 2);
    b.little(channels, 2);
    b.little(sampleRate, 4);
    b.little(sampleRate * channels * 4, 4);
    b.little(channels * 4, 2);
    b.little(32, 2);
    b.text("data");
    b.little(size, 4);
    for (const float sample : samples) {
        uint32_t bits;
        std::memcpy(&bits, &sample, 4);
        b.little(bits, 4);
    }
    return b;
}

// 16-bit mono at 48 kHz.
Bytes aiff(const std::vector<int16_t>& samples) {
    const auto size = static_cast<uint32_t>(samples.size() * 2);
    Bytes b;
    b.text("FORM");
    b.big(4 + 26 + 16 + size, 4);
    b.text("AIFFCOMM");
    b.big(18, 4);
    b.big(1, 2);
    b.big(static_cast<uint32_t>(samples.size()), 4);
    b.big(16, 2);
    b.big(0x400E, 2);  // 48000 as an 80-bit float.
    b.big(0xBB800000, 4);
    b.big(0, 4);
    b.text("SSND");
    b.big(8 + size, 4);
    b.big(0, 4);
    b.big(0, 4);
    for (const auto sample : samples) b.big(static_cast<uint16_t>(sample), 2);
    return b;
}

// 16-bit mono at 48 kHz, in one uncompressed frame. Takes 16 to 256 samples.
Bytes flac(const std::vector<int16_t>& samples) {
    const auto count = static_cast<uint32_t>(samples.size());
    Bytes b;
    b.text("fLaC");
    b.big(0x80000000u | 34, 4);  // The last metadata block, with the stream info.
    b.big(count, 2);
    b.big(count, 2);
    b.big(0, 3);
    b.big(0, 3);
    b.big(48000u << 12 | 15u << 4, 4);  // Rate, one channel, 16 bits.
    b.big(count, 4);
    for (int i = 0; i < 4; ++i) b.big(0, 4);  // No MD5.

    const auto frame = b.data.size();
    const auto checksum = [&](uint32_t polynomial, int bits) {
        uint32_t crc = 0;
        for (size_t i = frame; i < b.data.size(); ++i) {
            crc ^= static_cast<uint32_t>(b.data[i]) << (bits - 8);
            for (int bit = 0; bit < 8; ++bit) crc = (crc << 1) ^ (crc >> (bits - 1) & 1 ? polynomial : 0);
            crc &= (1u << bits) - 1;
        }
        b.big(crc, bits / 8);
    };
    b.big(0xFFF86A08, 4);  // 48 kHz, mono, 16 bits, with the length in one byte.
    b.big(0, 1);
    b.big(count - 1, 1);
    checksum(0x07, 8);
    b.big(0x02, 1);  // Samples as they are.
    for (const auto sample : samples) b.big(static_cast<uint16_t>(sample), 2);
    checksum(0x8005, 16);
    return b;
}

Impulse mono(std::vector<float> samples, double sampleRate = 48000) {
    Impulse out;
    out.channels = {std::move(samples)};
    out.sampleRate = sampleRate;
    return out;
}

double energy(const std::vector<float>& taps) {
    double sum = 0;
    for (const float tap : taps) sum += static_cast<double>(tap) * static_cast<double>(tap);
    return sum;
}

double magnitude(const std::vector<float>& taps, double hz, double sampleRate) {
    std::complex<double> sum = 0;
    for (size_t i = 0; i < taps.size(); ++i)
        sum += static_cast<double>(taps[i]) * std::polar(1.0, -2 * std::numbers::pi * hz * static_cast<double>(i) / sampleRate);
    return std::abs(sum);
}

const ImpulseShape plain{0, 100, 100, false};

}  // namespace

TEST_CASE("impulse files are decoded") {
    std::string message;
    const auto stereo = decodeImpulse(wav({0.5f, -0.25f, 1.5f, 0.125f}, 2, 44100).data, message);
    REQUIRE(stereo);
    CHECK(stereo->sampleRate == 44100);
    CHECK(stereo->channels == std::vector<std::vector<float>>{{0.5f, 1.5f}, {-0.25f, 0.125f}});
    CHECK(!stereo->shortened);

    const auto apple = decodeImpulse(aiff({16384, -8192, 0}).data, message);
    REQUIRE(apple);
    CHECK(apple->sampleRate == 48000);
    CHECK(apple->channels == std::vector<std::vector<float>>{{0.5f, -0.25f, 0}});

    std::vector<int16_t> samples(16);
    samples[0] = 16384;
    samples[15] = -8192;
    const auto packed = decodeImpulse(flac(samples).data, message);
    REQUIRE(packed);
    CHECK(packed->sampleRate == 48000);
    std::vector<float> wanted(16);
    wanted[0] = 0.5f;
    wanted[15] = -0.25f;
    CHECK(packed->channels == std::vector<std::vector<float>>{wanted});
}

TEST_CASE("impulse files that cannot be used give a reason") {
    const auto reason = [](const Bytes& file) {
        std::string message;
        CHECK(!decodeImpulse(file.data, message));
        return message;
    };
    Bytes text;
    text.text("this is not a sound file at all, only some text");
    CHECK(reason(text) == "Not a WAV, AIFF or FLAC file");
    CHECK(reason({}) == "Not a WAV, AIFF or FLAC file");
    CHECK(reason(wav({1, 2, 3, 4}, 4, 48000)) == "Impulse responses must be mono or stereo, not 4 channels");
    CHECK(reason(wav({}, 1, 48000)) == "The file contains no sound");
    CHECK(reason(wav({1, std::numeric_limits<float>::quiet_NaN()}, 1, 48000)) == "The file contains samples that are not numbers");
    CHECK(reason(wav({1}, 1, 100)) == "Unsupported sample rate: 100");
}

TEST_CASE("long impulse files are cut and end in a fade") {
    std::string message;
    const auto impulse = decodeImpulse(wav(std::vector<float>(21 * 8000, 0.5f), 1, 8000).data, message);
    REQUIRE(impulse);
    CHECK(impulse->shortened);
    CHECK(impulse->channels[0].size() == 20 * 8000);
    const auto taps = shapeImpulse(*impulse, plain, 8000)[0];
    CHECK(taps.size() == 20 * 8000);
    CHECK(taps[taps.size() - 401] == 0.5f);
    CHECK(taps.back() < 0.01f);
}

TEST_CASE("impulse responses are trimmed and normalised") {
    std::vector<float> ramp(48000);
    for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = static_cast<float>(i) / 48000;
    CHECK(shapeImpulse(mono(ramp), plain, 48000)[0] == ramp);

    const auto cut = shapeImpulse(mono(ramp), {25, 50, 100, false}, 48000)[0];
    CHECK(cut.size() == 18000);
    CHECK(cut[0] == ramp[12000]);
    CHECK(cut[15599] == ramp[27599]);
    CHECK(cut.back() < 0.001f);

    CHECK(energy(shapeImpulse(mono(ramp), {25, 50, 100, true}, 48000)[0]) == doctest::Approx(1).epsilon(1e-4));
    Impulse stereo = mono({1, 0});
    stereo.channels.push_back({0, 3});
    const auto both = shapeImpulse(stereo, {}, 48000);
    CHECK(energy(both[0]) + energy(both[1]) == doctest::Approx(2));
    CHECK(both[1][1] == doctest::Approx(3 * both[0][0]));
    // Silence stays silent.
    CHECK(energy(shapeImpulse(mono({0, 0, 0}), {}, 48000)[0]) == 0);
}

TEST_CASE("resampled impulse responses keep their frequency response") {
    // A smooth pulse in the middle, so that the resampling filter is not cut off.
    std::vector<float> pulse(4410);
    for (size_t i = 0; i < pulse.size(); ++i) {
        const double t = (static_cast<double>(i) - 2205) / 3;
        pulse[i] = static_cast<float>(std::exp(-t * t));
    }
    for (const double sampleRate : {48000.0, 96000.0, 22050.0}) {
        CAPTURE(sampleRate);
        const auto taps = shapeImpulse(mono(pulse, 44100), plain, sampleRate)[0];
        CHECK(taps.size() == static_cast<size_t>(std::ceil(4410 * sampleRate / 44100)));
        for (const double hz : {0.0, 1000.0, 5000.0})
            CHECK(magnitude(taps, hz, sampleRate) == doctest::Approx(magnitude(pulse, hz, 44100)).epsilon(0.001));
    }
    // Twice as long is an octave lower.
    const auto slow = shapeImpulse(mono(pulse, 44100), {0, 100, 200, false}, 44100)[0];
    CHECK(slow.size() == 8820);
    CHECK(magnitude(slow, 2500, 44100) == doctest::Approx(magnitude(pulse, 5000, 44100)).epsilon(0.001));
}
