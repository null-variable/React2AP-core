#include "resources/wavetable.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <string>
#include <vector>

#include "doctest/doctest.h"

using namespace react2ap;

namespace {

// 32-bit float samples at 48 kHz, interleaved. `clm` is the text of the chunk with the frame length.
std::vector<std::byte> wav(const std::vector<float>& samples, uint32_t channels = 1, const std::string& clm = "") {
    std::string b;
    const auto put = [&](uint32_t value, int size) {
        for (int i = 0; i < size; ++i) b += static_cast<char>(value >> (8 * i) & 0xFF);
    };
    const auto size = static_cast<uint32_t>(samples.size() * 4);
    const auto padded = static_cast<uint32_t>(clm.size() + clm.size() % 2);
    b += "RIFF";
    put(36 + size + (clm.empty() ? 0 : 8 + padded), 4);
    b += "WAVEfmt ";
    put(16, 4), put(3, 2), put(channels, 2), put(48000, 4), put(48000 * channels * 4, 4), put(channels * 4, 2), put(32, 2);
    if (!clm.empty()) {
        b += "clm ";
        put(static_cast<uint32_t>(clm.size()), 4);
        b += clm;
        b.resize(b.size() + padded - clm.size());
    }
    b += "data";
    put(size, 4);
    for (const float sample : samples) {
        uint32_t bits = 0;
        std::memcpy(&bits, &sample, 4);
        put(bits, 4);
    }
    std::vector<std::byte> bytes(b.size());
    std::memcpy(bytes.data(), b.data(), b.size());
    return bytes;
}

// Frame n is a sine with the amplitude 1 / (n + 1).
std::vector<float> sines(int frames, int length) {
    std::vector<float> out;
    for (int n = 0; n < frames; ++n)
        for (int i = 0; i < length; ++i)
            out.push_back(static_cast<float>(std::sin(2 * std::numbers::pi * i / length) / (n + 1)));
    return out;
}

std::string reason(const std::vector<std::byte>& file) {
    std::string message;
    CHECK(!decodeWavetable(file, message));
    return message;
}

}  // namespace

TEST_CASE("wavetable files are split into frames") {
    std::string message;
    const auto usual = decodeWavetable(wav(sines(3, 2048)), message);
    REQUIRE(usual);
    CHECK(usual->frames() == 3);
    for (int n = 0; n < 3; ++n) CHECK(usual->read(0, n, 0.25) == doctest::Approx(1.0 / (n + 1)).epsilon(1e-3));

    // What is left behind the last whole frame is not used.
    auto samples = sines(4, 256);
    samples.resize(samples.size() + 100, 1.0f);
    const auto marked = decodeWavetable(wav(samples, 1, "<!>256 10000000 wavetable"), message);
    REQUIRE(marked);
    CHECK(marked->frames() == 4);
    CHECK(marked->read(0, 3, 0.75) == doctest::Approx(-0.25).epsilon(1e-3));

    const auto many = decodeWavetable(wav(sines(300, 32), 1, "<!>32 "), message);
    REQUIRE(many);
    CHECK(many->frames() == maxWavetableFrames);
}

TEST_CASE("wavetables use the left channel and drop the constant part") {
    std::vector<float> samples;
    for (const float sample : sines(1, 2048)) {
        samples.push_back(sample + 0.5f);
        samples.push_back(-1);
    }
    std::string message;
    const auto table = decodeWavetable(wav(samples, 2), message);
    REQUIRE(table);
    CHECK(table->frames() == 1);
    CHECK(table->read(0, 0, 0.25) == doctest::Approx(1).epsilon(1e-3));
    CHECK(table->read(0, 0, 0.75) == doctest::Approx(-1).epsilon(1e-3));
}

TEST_CASE("wavetable files that cannot be used") {
    CHECK(reason(wav(sines(1, 1024))) == "The file is shorter than one frame of 2048 samples");
    CHECK(reason(wav(sines(1, 2048), 1, "<!>1000 ")) == "Unsupported frame length: 1000");
    CHECK(reason(wav(sines(1, 2048), 1, "<!>16 ")) == "Unsupported frame length: 16");
    CHECK(reason(wav(sines(1, 2048), 1, "<!>8192 ")) == "Unsupported frame length: 8192");
    CHECK(reason({}) == "Not a WAV, AIFF or FLAC file");
}
