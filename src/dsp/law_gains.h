// A pair of gains derived from one moving value and a selectable law, as in pan and mix.
#pragma once

#include <algorithm>
#include <utility>

#include "dsp/crossfade.h"
#include "engine/block.h"

namespace react2ap {

using GainPair = std::pair<float, float>;

class LawGains {
public:
    using Compute = GainPair (*)(int law, double value);

    LawGains(const Setting& valueSetting, const Setting& lawSetting, Compute computeGains)
        : value(valueSetting), law(lawSetting), compute(computeGains) {}

    void prepare(double sampleRate) { fade.prepare(sampleRate); }

    void reset() {
        fade.snap(law.value());
        cached = false;
    }

    // Calls apply(index, firstGain, secondGain) for every sample.
    template <typename F>
    void run(int phase, int frames, F&& apply) {
        fade.request(law.value());
        if (!value.moving && !fade.active()) {
            if (!cached || cachedValue != value.value() || cachedLaw != fade.target()) {
                cachedValue = value.value();
                cachedLaw = fade.target();
                gains = gainsFor(cachedLaw, cachedValue);
                cached = true;
            }
            const auto [first, second] = gains;
            for (int i = 0; i < frames; ++i) apply(i, first, second);
            return;
        }

        forEachSegment(phase, frames, [&](int segment, int start, int count, int segmentPhase) {
            for (int done = 0; done < count;) {
                fade.request(law.value());
                const bool fading = fade.active();
                const int length = fading ? std::min(count - done, fade.remaining()) : count - done;
                const auto a = gainsFor(fade.target(), value.segmentStart(segment));
                const auto b = gainsFor(fade.target(), value.segmentEnd(segment));
                const auto oldA = fading ? gainsFor(fade.source(), value.segmentStart(segment)) : a;
                const auto oldB = fading ? gainsFor(fade.source(), value.segmentEnd(segment)) : b;
                for (int i = 0; i < length; ++i) {
                    const float t = static_cast<float>(segmentPhase + done + i) / static_cast<float>(controlInterval);
                    float first = a.first + (b.first - a.first) * t;
                    float second = a.second + (b.second - a.second) * t;
                    if (fading) {
                        const float progress = fade.progress(i);
                        const float oldFirst = oldA.first + (oldB.first - oldA.first) * t;
                        const float oldSecond = oldA.second + (oldB.second - oldA.second) * t;
                        first = oldFirst + (first - oldFirst) * progress;
                        second = oldSecond + (second - oldSecond) * progress;
                    }
                    apply(start + done + i, first, second);
                }
                fade.advance(length);
                done += length;
            }
        });
    }

private:
    GainPair gainsFor(double lawIndex, double v) const { return compute(static_cast<int>(lawIndex), v); }

    const Setting& value;
    const Setting& law;
    Compute compute;
    Crossfade fade;
    bool cached = false;
    double cachedValue = 0, cachedLaw = 0;
    GainPair gains;
};

}  // namespace react2ap
