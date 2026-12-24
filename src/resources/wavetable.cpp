#include "resources/wavetable.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdint>
#include <string_view>

#include "dsp/fft.h"
#include "resources/impulse.h"

namespace react2ap {
namespace {

constexpr int usualFrameLength = 2048;

// Enough for the longest table at the lowest sample rate a file may have.
constexpr double maxSeconds = maxWavetableFrames * maxFrameLength / 8000.0;

// Synthesizers write the frame length into a chunk of the WAV file, as text such as "<!>2048 ...".
int findFrameLength(std::span<const std::byte> file) {
    const std::string_view text(reinterpret_cast<const char*>(file.data()), file.size());
    if (!text.starts_with("RIFF")) return usualFrameLength;
    for (size_t at = 12; at + 8 <= text.size();) {
        uint32_t size = 0;
        for (size_t i = 0; i < 4; ++i) size |= std::to_integer<uint32_t>(file[at + 4 + i]) << (8 * i);
        const auto content = text.substr(at + 8, size);
        if (text.substr(at, 4) == "clm " && content.starts_with("<!>")) {
            int length = 0;
            const auto digits = content.substr(3);
            const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), length);
            return result.ec == std::errc() ? length : usualFrameLength;
        }
        at += 8 + static_cast<size_t>(size) + size % 2;
    }
    return usualFrameLength;
}

}  // namespace

Wavetable::Wavetable(std::span<const float> samples, int frameLength)
    : frameCount(static_cast<int>(
          std::min(samples.size() / static_cast<size_t>(frameLength), static_cast<size_t>(maxWavetableFrames)))),
      levels{std::min(WaveTables::levels.most, frameLength / 2 - 1)},
      tables(static_cast<size_t>(levels.last() + 1)) {
    // The interpolation needs some samples per period of the highest harmonic to stay clean.
    constexpr int samplesPerHarmonic = 16, shortest = 512;
    for (size_t level = 0; level < tables.size(); ++level) {
        const auto wanted = static_cast<unsigned>(levels.harmonicsOf(static_cast<int>(level)) * samplesPerHarmonic);
        tables[level].length = std::clamp(static_cast<int>(std::bit_ceil(wanted)), shortest, WaveTables::length);
        tables[level].samples.resize(static_cast<size_t>(frameCount) * static_cast<size_t>(tables[level].length + 3));
    }

    RealFft analysis(frameLength);
    AlignedBuffer frame(static_cast<size_t>(frameLength)), spectrum(static_cast<size_t>(frameLength));
    AlignedBuffer bins(static_cast<size_t>(WaveTables::length)), wave(static_cast<size_t>(WaveTables::length));
    std::unique_ptr<RealFft> synthesis;
    for (size_t level = 0; level < tables.size(); ++level) {
        auto& table = tables[level];
        if (!synthesis || synthesis->size() != table.length) synthesis = std::make_unique<RealFft>(table.length);
        const auto used = static_cast<size_t>(2 * levels.harmonicsOf(static_cast<int>(level)) + 2);
        for (size_t n = 0; n < static_cast<size_t>(frameCount); ++n) {
            std::copy_n(samples.begin() + static_cast<std::ptrdiff_t>(n * frame.size()), frame.size(), frame.begin());
            analysis.forwardOrdered(frame.data(), spectrum.data());
            // Without the constant part and the Nyquist frequency, which come first.
            std::fill(bins.begin(), bins.end(), 0.0f);
            for (size_t i = 2; i < used; ++i) bins[i] = spectrum[i] / static_cast<float>(frameLength);
            synthesis->inverseOrdered(bins.data(), wave.data());
            writePeriod(wave.data(), table.length, table.samples.data() + n * static_cast<size_t>(table.length + 3));
        }
    }
}

std::shared_ptr<const Wavetable> decodeWavetable(std::span<const std::byte> file, std::string& message) {
    const auto sound = decodeImpulse(file, message, maxSeconds);
    if (!sound) return nullptr;
    const int length = findFrameLength(file);
    if (length < minFrameLength || length > maxFrameLength || !std::has_single_bit(static_cast<unsigned>(length))) {
        message = "Unsupported frame length: " + std::to_string(length);
        return nullptr;
    }
    const auto& samples = sound->channels[0];
    if (samples.size() < static_cast<size_t>(length)) {
        message = "The file is shorter than one frame of " + std::to_string(length) + " samples";
        return nullptr;
    }
    return std::make_shared<Wavetable>(samples, length);
}

}  // namespace react2ap
