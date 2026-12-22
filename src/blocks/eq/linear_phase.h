// The linear-phase mode of `eq`: one FIR with the magnitude of all bands together.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <vector>

#include "dsp/adaptive_fir.h"
#include "dsp/filter_design.h"

namespace react2ap {

struct EqBand {
    FilterShape shape{FilterType::off};
    FilterValues values;

    bool operator==(const EqBand&) const = default;
};

using EqBands = std::array<EqBand, 24>;  // Unused bands are off.

// Turns bands into FIR kernels. Allocates only when created.
class EqFirDesigner {
public:
    EqFirDesigner(const FirLayout& layout, double rate)
        : sampleRate(rate), loader(layout), sines(loader.responseSize()), gains(sines.size()) {
        for (auto& response : responses) response.resize(sines.size());
        for (size_t i = 0; i < sines.size(); ++i) {
            const double s = std::sin(std::numbers::pi * static_cast<double>(i) / static_cast<double>(2 * (sines.size() - 1)));
            sines[i] = s * s;
        }
    }

    void design(const EqBands& bands, std::span<FirKernels> kernels) {
        auto& out = kernels[0];
        // Bands run in series. On stereo that is a product of 2x2 matrices, one per frequency.
        bool crosses = false, sidesDiffer = false;
        for (const auto& band : bands) {
            if (band.shape.type == FilterType::off) continue;
            crosses |= band.shape.channel == FilterChannel::mid || band.shape.channel == FilterChannel::side;
            sidesDiffer |= band.shape.channel == FilterChannel::left || band.shape.channel == FilterChannel::right;
        }
        std::fill(responses[leftToLeft].begin(), responses[leftToLeft].end(), 1.0);
        std::fill(responses[rightToRight].begin(), responses[rightToRight].end(), 1.0);
        std::fill(responses[rightToLeft].begin(), responses[rightToLeft].end(), 0.0);
        std::fill(responses[leftToRight].begin(), responses[leftToRight].end(), 0.0);
        for (const auto& band : bands)
            if (band.shape.type != FilterType::off) apply(band);

        const int right = sidesDiffer ? rightToRight : leftToLeft;
        const int fromLeft = sidesDiffer ? leftToRight : rightToLeft;
        out.route = {{{leftToLeft, crosses ? rightToLeft : FirKernels::none},
                      {crosses ? fromLeft : FirKernels::none, right}}};
        loader.load(responses[leftToLeft], leftToLeft, out);
        if (sidesDiffer) loader.load(responses[rightToRight], rightToRight, out);
        if (crosses) loader.load(responses[rightToLeft], rightToLeft, out);
        if (crosses && sidesDiffer) loader.load(responses[leftToRight], leftToRight, out);
    }

private:
    enum { leftToLeft, rightToRight, rightToLeft, leftToRight };

    void apply(const EqBand& band) {
        const auto filter = designFilter(band.shape, band.values, sampleRate);
        std::fill(gains.begin(), gains.end(), 1.0);
        for (int s = 0; s < filter.count; ++s) {
            const auto& section = filter.sections[static_cast<size_t>(s)];
            for (size_t i = 0; i < gains.size(); ++i) gains[i] *= section.power(sines[i]);
        }
        const auto channel = band.shape.channel;
        for (size_t i = 0; i < gains.size(); ++i) {
            const double gain = std::sqrt(gains[i]);
            double &ll = responses[leftToLeft][i], &rl = responses[rightToLeft][i];
            double &lr = responses[leftToRight][i], &rr = responses[rightToRight][i];
            if (channel == FilterChannel::stereo || channel == FilterChannel::left) {
                ll *= gain;
                rl *= gain;
            }
            if (channel == FilterChannel::stereo || channel == FilterChannel::right) {
                lr *= gain;
                rr *= gain;
            }
            if (channel == FilterChannel::mid || channel == FilterChannel::side) {
                const double same = (1 + gain) / 2;
                const double other = channel == FilterChannel::mid ? (gain - 1) / 2 : (1 - gain) / 2;
                const std::array before{ll, rl, lr, rr};
                ll = same * before[0] + other * before[2];
                rl = same * before[1] + other * before[3];
                lr = other * before[0] + same * before[2];
                rr = other * before[1] + same * before[3];
            }
        }
    }

    double sampleRate;
    LinearPhaseLoader loader;
    std::vector<double> sines;  // sin^2 of half the angle of each bin.
    std::vector<double> gains;
    std::array<std::vector<double>, 4> responses;
};

using LinearPhaseEq = AdaptiveFir<EqFirDesigner, EqBands>;

}  // namespace react2ap
