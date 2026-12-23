#include "resources/impulse.h"

#include <algorithm>
#include <cmath>
#include <optional>

#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#include <dr_wav.h>
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#include <dr_flac.h>

#include <CDSPResampler.h>

namespace react2ap {
namespace {

constexpr double fadeSeconds = 0.05;

// `read(frames, out)` returns how many interleaved frames it got, 0 at the end. The length in a file's
// header may be wrong, so it is not used.
template <typename Read>
std::shared_ptr<const Impulse> collect(unsigned channels, unsigned sampleRate, double maxSeconds, std::string& message, Read&& read) {
    if (channels < 1 || channels > 2) {
        message = "The file must be mono or stereo, not " + std::to_string(channels) + " channels";
        return nullptr;
    }
    if (sampleRate < 8000 || sampleRate > 768000) {
        message = "Unsupported sample rate: " + std::to_string(sampleRate);
        return nullptr;
    }
    auto out = std::make_shared<Impulse>();
    out->sampleRate = sampleRate;
    out->channels.resize(channels);
    const auto limit = static_cast<size_t>(maxSeconds * sampleRate);
    constexpr size_t blockFrames = 4096;
    std::vector<float> block(blockFrames * channels);
    while (const auto frames = static_cast<size_t>(read(blockFrames, block.data()))) {
        const size_t used = std::min(frames, limit - out->channels[0].size());
        for (size_t i = 0; i < used * channels; ++i) {
            if (!std::isfinite(block[i])) {
                message = "The file contains samples that are not numbers";
                return nullptr;
            }
            out->channels[i % channels].push_back(block[i]);
        }
        if (used < frames) {
            out->shortened = true;
            break;
        }
    }
    if (out->channels[0].empty()) {
        message = "The file contains no sound";
        return nullptr;
    }
    return out;
}

}  // namespace

std::vector<float> resample(const std::vector<float>& input, double from, double to, size_t length) {
    constexpr int blockFrames = 4096;
    constexpr double transitionPercent = 2, attenuation = 140;
    r8b::CDSPResampler resampler(from, to, blockFrames, transitionPercent, attenuation);
    std::vector<float> out(length);
    resampler.oneshot(input.data(), static_cast<int>(input.size()), out.data(), static_cast<int>(length));
    return out;
}

std::shared_ptr<const Impulse> decodeImpulse(std::span<const std::byte> file, std::string& message,
                                             double maxSeconds) {
    drwav wav;
    if (drwav_init_memory(&wav, file.data(), file.size(), nullptr)) {
        auto out = collect(wav.channels, wav.sampleRate, maxSeconds, message, [&](size_t frames, float* to) {
            return drwav_read_pcm_frames_f32(&wav, frames, to);
        });
        drwav_uninit(&wav);
        return out;
    }
    if (auto* flac = drflac_open_memory(file.data(), file.size(), nullptr)) {
        auto out = collect(flac->channels, flac->sampleRate, maxSeconds, message, [&](size_t frames, float* to) {
            return drflac_read_pcm_frames_f32(flac, frames, to);
        });
        drflac_close(flac);
        return out;
    }
    message = "Not a WAV, AIFF or FLAC file";
    return nullptr;
}

std::vector<std::vector<float>> shapeImpulse(const Impulse& impulse, const ImpulseShape& shape, double sampleRate) {
    // A longer response is the same samples at a lower rate. In whole Hz, because the resampler
    // overflows an int when the two rates have no common divisor of a sensible size.
    const double sourceRate = std::round(impulse.sampleRate * 100 / shape.stretch);
    const auto wanted = std::ceil(static_cast<double>(impulse.channels[0].size()) * sampleRate / sourceRate);
    const double limit = std::floor(maxImpulseSeconds * sampleRate);
    const auto whole = static_cast<size_t>(std::min(wanted, limit));

    const auto first = std::min(whole - 1, static_cast<size_t>(static_cast<double>(whole) * shape.start / 100));
    const auto rest = static_cast<double>(whole - first);
    const auto length = std::max<size_t>(1, static_cast<size_t>(std::llround(rest * shape.length / 100)));
    const bool isCut = first + length < whole || wanted > limit || impulse.shortened;
    const auto fade = isCut ? std::min(length, static_cast<size_t>(fadeSeconds * sampleRate)) : 0;

    std::vector<std::vector<float>> out;
    double energy = 0;
    for (const auto& channel : impulse.channels) {
        auto taps = channel;
        if (sourceRate != sampleRate) {
            taps = resample(channel, sourceRate, sampleRate, whole);
            // Keeps the frequency response, which adds up more or fewer taps now.
            const auto gain = static_cast<float>(sourceRate / sampleRate);
            for (auto& tap : taps) tap *= gain;
        }
        taps.resize(whole);
        taps.erase(taps.begin(), taps.begin() + static_cast<std::ptrdiff_t>(first));
        taps.resize(length);
        for (size_t i = 0; i < fade; ++i)
            taps[length - 1 - i] *= static_cast<float>(i + 1) / static_cast<float>(fade + 1);
        for (const float tap : taps) energy += static_cast<double>(tap) * static_cast<double>(tap);
        out.push_back(std::move(taps));
    }
    if (shape.normalize && energy > 0) {
        // The average of the channels, so that their balance stays.
        const auto gain = static_cast<float>(std::sqrt(static_cast<double>(out.size()) / energy));
        for (auto& taps : out)
            for (auto& tap : taps) tap *= gain;
    }
    return out;
}

}  // namespace react2ap
