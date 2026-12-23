#include "blocks/registry.h"

#include <utility>

namespace react2ap {

std::unique_ptr<Block> createBlock(std::string_view type, const Settings& settings) {
    using Make = std::unique_ptr<Block> (*)(const Settings&);
    static constexpr std::pair<std::string_view, Make> makers[] = {
        {"allpass", makeAllpass},
        {"analyzer", makeAnalyzer},
        {"chorus", makeChorus},
        {"comb", makeComb},
        {"bitcrusher", makeBitcrusher},
        {"compressor", makeCompressor},
        {"convolution", makeConvolution},
        {"correlation", makeCorrelation},
        {"crossover", makeCrossover},
        {"dcBlock", makeDcBlock},
        {"delay", makeDelay},
        {"delaySamples", makeDelaySamples},
        {"dynamicEq", makeDynamicEq},
        {"envelope", makeEnvelope},
        {"envelopeFollower", makeEnvelopeFollower},
        {"eq", makeEq},
        {"feedback", makeFeedback},
        {"filter", makeFilter},
        {"flanger", makeFlanger},
        {"formantFilter", makeFormantFilter},
        {"gain", makeGain},
        {"gate", makeGate},
        {"lfo", makeLfo},
        {"limiter", makeLimiter},
        {"loudness", makeLoudness},
        {"macro", makeMacro},
        {"meter", makeMeter},
        {"midiSource", makeMidiSource},
        {"mix", makeMix},
        {"oversample", makeOversample},
        {"pan", makePan},
        {"polarity", makePolarity},
        {"random", makeRandom},
        {"reverb", makeReverb},
        {"saturator", makeSaturator},
        {"scope", makeScope},
        {"select", makeSelect},
        {"stepSequencer", makeStepSequencer},
        {"stereo", makeStereo},
        {"transient", makeTransient},
        {"tremolo", makeTremolo},
        {"vibrato", makeVibrato},
        {"waveshaper", makeWaveshaper},
    };
    for (const auto& [name, make] : makers)
        if (name == type) return make(settings);
    return nullptr;
}

}  // namespace react2ap
