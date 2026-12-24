#include "resources/sample.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "resources/impulse.h"

namespace react2ap {
namespace {

constexpr size_t maxLevels = 10;
constexpr size_t shortestCopy = 32;
constexpr double windowShape = 6;  // Of the Kaiser window.

const SincTable& sharedSinc() {
    static const SincTable table;
    return table;
}

// The modified Bessel function of the first kind and order 0.
double bessel(double x) {
    double sum = 1, term = 1;
    for (int n = 1; n < 40; ++n) {
        term *= x * x / (4.0 * n * n);
        sum += term;
    }
    return sum;
}

}  // namespace

SincTable::SincTable() : rows(phases + 1) {
    constexpr double reach = points / 2;
    for (size_t row = 0; row < rows.size(); ++row) {
        std::array<double, points> exact{};
        double sum = 0;
        for (size_t i = 0; i < points; ++i) {
            const double distance = static_cast<double>(i) - (reach - 1) - static_cast<double>(row) / phases;
            const double angle = std::numbers::pi * distance;
            const double inside = std::max(0.0, 1 - distance * distance / (reach * reach));
            exact[i] = (distance == 0 ? 1 : std::sin(angle) / angle) * bessel(windowShape * std::sqrt(inside)) / bessel(windowShape);
            sum += exact[i];
        }
        for (size_t i = 0; i < points; ++i) rows[row][i] = static_cast<float>(exact[i] / sum);
    }
}

Sample::Sample(const std::vector<std::vector<float>>& channels, double sampleRate)
    : sinc(sharedSinc()), frames(channels[0].size()), rate(sampleRate) {
    auto current = channels;
    for (double scale = 1;; scale /= 2) {
        const size_t length = current[0].size();
        auto& level = levels.emplace_back();
        level.scale = scale;
        level.length = static_cast<int>(length);
        for (const auto& channel : current) {
            auto& padded = level.channels.emplace_back();
            padded.assign(length + 2 * padding, 0.0f);
            std::copy(channel.begin(), channel.end(), padded.begin() + padding);
        }
        if (levels.size() == maxLevels || length < 2 * shortestCopy) break;
        for (auto& channel : current) channel = resample(channel, 2, 1, (length + 1) / 2);
    }
}

float Sample::octavesFor(double step) const {
    if (step <= 1) return 0;
    return static_cast<float>(std::min(std::log2(step), static_cast<double>(levels.size() - 1)));
}

std::shared_ptr<const Sample> decodeSample(std::span<const std::byte> file, std::string& message) {
    const auto sound = decodeImpulse(file, message, maxSampleSeconds);
    return sound ? std::make_shared<Sample>(sound->channels, sound->sampleRate) : nullptr;
}

}  // namespace react2ap
