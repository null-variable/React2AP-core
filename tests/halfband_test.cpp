#include "dsp/halfband.h"

#include <complex>

#include "doctest/doctest.h"

using namespace react2ap;

TEST_CASE("half-band filters keep the passband and remove its images and aliases") {
    constexpr int length = 4096;
    const auto level = [](const std::vector<float>& signal, double frequency) {
        std::complex<double> sum = 0;
        for (size_t i = 0; i < signal.size(); ++i)
            sum += static_cast<double>(signal[i]) *
                   std::polar(1.0, -2 * std::numbers::pi * frequency * static_cast<double>(i));
        return 20 * std::log10(std::abs(sum) + 1e-12);
    };
    const double unity = 20 * std::log10(2);  // Going up doubles the number of samples.
    for (const bool linear : {false, true})
        for (const double passband : {0.225, 0.1125, 0.05625, 0.028125}) {
            CAPTURE(linear);
            CAPTURE(passband);
            Halfband filter;
            filter.prepare(linear, passband, length);
            std::vector<float> input(length), high(2 * length), low(length);
            input[0] = 1;
            filter.up(0, input.data(), high.data(), length);
            for (int i = 0; i <= 20; ++i) {
                CAPTURE(i);
                CHECK(std::fabs(level(high, passband * i / 20) - unity) < 0.01);
                CHECK(level(high, 0.5 - passband * i / 20) < unity - 100);
            }

            // On the way down, sound that would fold into the passband must be gone.
            for (int i = 1; i < 20; ++i) {
                CAPTURE(i);
                const double frequency = 0.5 - passband * i / 20;
                std::vector<float> tone(2 * length);
                for (size_t s = 0; s < tone.size(); ++s)
                    tone[s] = static_cast<float>(std::sin(2 * std::numbers::pi * frequency * static_cast<double>(s)));
                filter.reset();
                filter.down(0, tone.data(), low.data(), length);
                float largest = 0;
                for (size_t s = length / 2; s < low.size(); ++s) largest = std::max(largest, std::fabs(low[s]));
                CHECK(largest < 1.1e-5f);
            }
        }
}
