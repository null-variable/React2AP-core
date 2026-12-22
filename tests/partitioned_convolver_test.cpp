#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "dsp/partitioned_convolver.h"

using namespace react2ap;

namespace {

using Channel = std::vector<float>;

Channel randomTaps(int length, uint32_t state) {
    Channel out(static_cast<size_t>(length));
    for (auto& x : out) {
        state = state * 1664525 + 1013904223;
        x = static_cast<float>(static_cast<int32_t>(state)) / 2147483648.0f;
    }
    return out;
}

// Sparse input, so that the expected output is a short sum of shifted responses.
const std::vector<std::pair<int, float>> clicks{{0, 1.0f}, {63, -0.5f}, {1000, 0.7f}, {20011, 0.9f}, {70001, -0.8f}};

float largestError(PartitionedConvolver& convolver, const std::vector<Channel>& responses, int bufferSize) {
    const int length = static_cast<int>(responses[0].size());
    const int total = 72000 + length + convolver.latencySamples();
    std::array<Channel, 2> audio, expected;
    for (size_t c = 0; c < 2; ++c) {
        audio[c].assign(static_cast<size_t>(total), 0.0f);
        expected[c] = audio[c];
        const auto& taps = responses[std::min(c, responses.size() - 1)];
        for (const auto& [at, level] : clicks) {
            const float gain = c == 0 ? level : -0.5f * level;
            audio[c][static_cast<size_t>(at)] = gain;
            for (int i = 0; i < length; ++i)
                expected[c][static_cast<size_t>(at + convolver.latencySamples() + i)] +=
                    gain * taps[static_cast<size_t>(i)];
        }
    }
    for (int start = 0; start < total; start += bufferSize) {
        const std::array<float*, 2> out{audio[0].data() + start, audio[1].data() + start};
        convolver.process({out[0], out[1]}, out, std::min(bufferSize, total - start));
    }
    float largest = 0;
    for (size_t c = 0; c < 2; ++c)
        for (size_t i = 0; i < audio[c].size(); ++i) largest = std::max(largest, std::fabs(audio[c][i] - expected[c][i]));
    return largest;
}

}  // namespace

TEST_CASE("partitioned convolution matches the direct sum") {
    for (const int latency : {0, 256, 1024})
        for (const int length : {1, 64, 65, 257, 5000, 100000})
            for (const int bufferSize : {37, 512, 4096}) {
                CAPTURE(latency);
                CAPTURE(length);
                CAPTURE(bufferSize);
                const std::vector<Channel> responses{randomTaps(length, 1), randomTaps(length, 2)};
                PartitionedConvolver convolver(responses, latency);
                CHECK(largestError(convolver, responses, bufferSize) < 1e-4f);
            }
}

TEST_CASE("partitioned convolution with one response starts over after a reset") {
    const std::vector<Channel> responses{randomTaps(100000, 3)};
    PartitionedConvolver convolver(responses, 0);
    CHECK(largestError(convolver, responses, 1) < 1e-4f);
    // Stops in the middle of every partition, with sound left in all of them.
    auto loud = randomTaps(50001, 4);
    convolver.process({loud.data(), loud.data()}, {loud.data(), loud.data()}, 50001);
    convolver.reset();
    CHECK(largestError(convolver, responses, 512) < 1e-4f);
}
