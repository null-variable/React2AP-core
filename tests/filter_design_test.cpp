#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

#include "dsp/filter_design.h"

using namespace react2ap;

namespace {

// The analog response written out separately from the design code.
double analogPower(const FilterShape& shape, const FilterValues& v, double frequency) {
    const std::complex<double> s(0, frequency / v.frequency);
    const double a = std::pow(10.0, v.gain / 40), r = std::sqrt(a), g = a * a;
    const auto s2 = s * s;
    switch (shape.type) {
        case FilterType::lowpass:
        case FilterType::highpass: {
            const bool low = shape.type == FilterType::lowpass;
            if (shape.order == 1) return std::norm((low ? 1.0 : s) / (1.0 + s));
            double power = 1;
            for (int i = 0; i < shape.order / 2; ++i) {
                double k = 2 * std::sin(std::numbers::pi * (2 * i + 1) / (2 * shape.order));
                if (i == 0) k /= v.q * std::numbers::sqrt2;
                power *= std::norm((low ? 1.0 : s2) / (1.0 + k * s + s2));
            }
            return power;
        }
        case FilterType::bandpass: return std::norm(s / v.q / (1.0 + s / v.q + s2));
        case FilterType::notch: return std::norm((1.0 + s2) / (1.0 + s / v.q + s2));
        case FilterType::peak: return std::norm((1.0 + s * a / v.q + s2) / (1.0 + s / (a * v.q) + s2));
        case FilterType::lowshelf: return std::norm(a * (s2 + r / v.q * s + a) / (a * s2 + r / v.q * s + 1.0));
        case FilterType::highshelf: return std::norm(a * (a * s2 + r / v.q * s + 1.0) / (s2 + r / v.q * s + a));
        case FilterType::tilt: return std::norm((1.0 + g * s) / (g + s));
        case FilterType::off:
        case FilterType::allpass: return 1;
    }
    return 0;
}

double sectionPower(const SectionCoefficients& c, double angle) {
    // Rebuilds the response from the float coefficients the filter really runs with.
    const double g = static_cast<double>(c.svf.a2) / c.svf.a1, k = c.svf.k;
    const std::complex<double> s = std::complex<double>(0, std::tan(angle / 2)) / g;
    return std::norm((static_cast<double>(c.low) + static_cast<double>(c.band) * s + static_cast<double>(c.high) * s * s) /
                     (1.0 + k * s + s * s));
}

}  // namespace

TEST_CASE("filters stay within 0.1 dB of the analog response up to a quarter of Nyquist") {
    std::vector<FilterShape> shapes;
    for (const int order : {1, 2, 4, 6, 8, 12, 16})
        for (const auto type : {FilterType::lowpass, FilterType::highpass}) shapes.push_back({type, order});
    for (const auto type : {FilterType::bandpass, FilterType::notch, FilterType::peak, FilterType::lowshelf,
                            FilterType::highshelf, FilterType::tilt, FilterType::allpass})
        shapes.push_back({type, 2});

    for (const auto& shape : shapes) {
        const bool hasGain = shape.type >= FilterType::peak && shape.type <= FilterType::tilt;
        double worst = 0;
        FilterValues worstValues;
        double worstRate = 0, worstAt = 0;
        for (const double sampleRate : {44100.0, 48000.0, 88200.0, 96000.0, 192000.0})
            for (double frequency = 20; frequency <= 20000; frequency *= 1.13)
                for (const double q : {0.1, 0.25, 0.707, 1.5, 4.0, 9.0, 18.0})
                    for (const double gain : {-30.0, -11.0, -1.0, 0.0, 1.0, 11.0, 30.0}) {
                        if (!hasGain && gain != 0) continue;
                        const FilterValues values{frequency, q, gain};
                        const auto design = designFilter(shape, values, sampleRate);
                        for (double at = 10; at <= sampleRate / 8; at *= 1.07) {
                            const double wanted = 10 * std::log10(analogPower(shape, values, at));
                            if (wanted < -60) continue;
                            double power = 1;
                            for (int i = 0; i < design.count; ++i)
                                power *= sectionPower(design.sections[static_cast<size_t>(i)],
                                                      2 * std::numbers::pi * at / sampleRate);
                            const double error = std::fabs(10 * std::log10(power) - wanted);
                            if (!(error <= worst)) {
                                worst = error;
                                worstValues = values;
                                worstRate = sampleRate;
                                worstAt = at;
                            }
                        }
                    }
        CAPTURE(static_cast<int>(shape.type));
        CAPTURE(shape.order);
        CAPTURE(worstValues.frequency);
        CAPTURE(worstValues.q);
        CAPTURE(worstValues.gain);
        CAPTURE(worstRate);
        CAPTURE(worstAt);
        CHECK(worst <= 0.1);
    }
}

TEST_CASE("filter designs are stable and finite for every setting and sample rate") {
    int bad = 0;
    for (int type = 0; type < 9; ++type)
        for (const int order : {1, 2, 8, 16})
            for (const double sampleRate : {8000.0, 22050.0, 32000.0, 44100.0, 48000.0, 192000.0, 768000.0})
                for (double frequency = 20; frequency <= 20000; frequency *= 1.031)
                    for (const double q : {0.1, 0.5, 0.707, 3.0, 18.0})
                        for (const double gain : {-30.0, -6.0, 0.0, 0.0001, 6.0, 30.0}) {
                            const auto design =
                                designFilter({static_cast<FilterType>(type), order}, {frequency, q, gain}, sampleRate);
                            bad += !(std::isfinite(design.decaySamples) && design.decaySamples >= 0);
                            for (int i = 0; i < design.count; ++i) {
                                const auto& c = design.sections[static_cast<size_t>(i)];
                                bad += !(c.svf.k > 0 && c.svf.a1 > 0 && c.svf.a2 > 0 && c.svf.a3 > 0);
                                bad += !(std::isfinite(c.low) && std::isfinite(c.band) && std::isfinite(c.high));
                            }
                        }
    CHECK(bad == 0);
}
