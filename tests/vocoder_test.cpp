#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

#include "doctest/doctest.h"
#include "dsp/band_filters.h"
#include "rendering.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

Document vocoder(const std::string& settings) {
    Document d;
    d.nodes = node("n", "vocoder", settings);
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "output_main:in");
    return d;
}

// The amplitude of every band once a sine has settled. Taken from the RMS, because the samples of a high
// sine may all miss its peaks.
std::vector<double> bandLevels(const BandLayout& layout, double frequency) {
    const auto design = designBands(layout, 1, 1, false);
    std::vector<BandFilters> filters(layout.count / 4);
    std::vector<double> levels(layout.count);
    const int length = static_cast<int>(layout.sampleRate / 2);
    for (int i = 0; i < length; ++i) {
        const auto x = static_cast<float>(std::sin(2 * std::numbers::pi * frequency / layout.sampleRate * i));
        for (size_t g = 0; g < filters.size(); ++g) {
            const auto out = filters[g].process(x, design.groups[g]);
            if (i < length * 3 / 4) continue;
            for (size_t n = 0; n < 4; ++n)
                levels[g * 4 + n] += static_cast<double>(out[n]) * static_cast<double>(out[n]);
        }
    }
    for (auto& level : levels) level = std::sqrt(2 * level / (length - length * 3 / 4));
    return levels;
}

}  // namespace

TEST_CASE("the bands of the vocoder keep a sine 24 dB out of all but their neighbours") {
    for (const double sampleRate : {44100.0, 48000.0, 96000.0})
        for (const size_t count : {8u, 16u, 24u, 32u, 40u}) {
            BandLayout layout;
            layout.count = count;
            layout.sampleRate = sampleRate;
            for (size_t band = 0; band < count; band += count == 8 ? 1 : 5) {
                CAPTURE(sampleRate);
                CAPTURE(count);
                CAPTURE(band);
                const auto levels = bandLevels(layout, layout.centre(band));
                CHECK(std::fabs(20 * std::log10(levels[band])) < 0.6);
                for (size_t other = 0; other < count; ++other)
                    if (other + 2 <= band || other >= band + 2) CHECK(20 * std::log10(levels[band] / levels[other]) >= 24);
            }
        }
}

TEST_CASE("neighbouring bands of the vocoder meet at -3 dB") {
    const BandLayout layout;
    for (const size_t band : {2u, 7u, 12u}) {
        CAPTURE(band);
        const auto levels = bandLevels(layout, std::sqrt(layout.centre(band) * layout.centre(band + 1)));
        CHECK(std::fabs(20 * std::log10(levels[band]) + 3) < 0.2);
        CHECK(std::fabs(20 * std::log10(levels[band + 1]) + 3) < 0.2);
    }
}

TEST_CASE("the vocoder is silent without a voice or a carrier") {
    const auto silence = constant(9600, 0, 0);
    CHECK(largestDifference(render(vocoder(""), silence), silence) == 0);

    // The delay is longer than the sound, so the carrier stays silent.
    auto d = vocoder(R"("sibilance":{"const":100})");
    d.nodes += "," + node("late", "delaySamples", R"("samples":{"const":20000})");
    d.edges += "," + edge("input_main:out", "late:in") + "," + edge("late:out", "n:sidechain");
    CHECK(largestDifference(render(d, noise(9600)), silence) == 0);
}

TEST_CASE("the noise of the vocoder is the same after each start and each rest") {
    const auto d = vocoder(R"("release":{"const":1})");
    const auto input = noise(4800);
    const auto engine = makeEngine(d);
    engine->activate(48000, 512);
    const auto first = run(*engine, input, 512);
    CHECK(largestDifference(first, constant(4800, 0, 0)) > 0.01f);
    engine->reset();
    CHECK(largestDifference(run(*engine, input, 512), first) == 0);

    // Sound that starts in the middle of a buffer, at first and after the engine has let the block rest.
    auto pause = constant(96000, 0, 0);
    for (size_t c = 0; c < 2; ++c) {
        std::copy(input[c].begin(), input[c].end(), pause[c].begin() + 311);
        std::copy(input[c].begin(), input[c].end(), pause[c].begin() + 80011);
    }
    const auto expected = render(d, pause);
    for (const int size : {1, 37, 4096}) {
        CAPTURE(size);
        const auto other = makeEngine(d);
        other->activate(48000, size);
        CHECK(largestDifference(run(*other, pause, size), expected) <= 1e-5f);
    }
}
