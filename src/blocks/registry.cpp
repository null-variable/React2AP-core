#include "blocks/registry.h"

#include <utility>

#include "engine/block_library.h"

namespace react2ap {

std::unique_ptr<Block> createBlock(const Node& node, const Settings& settings) {
    return node.block->own ? makeOwnBlock(*node.block, node.version, settings) : createBlock(node.type, settings);
}

std::unique_ptr<Block> createBlock(std::string_view type, const Settings& settings) {
    using Make = std::unique_ptr<Block> (*)(const Settings&);
    static constexpr std::pair<std::string_view, Make> makers[] = {
        {"allpass", makeAllpass},
        {"analyzer", makeAnalyzer},
        {"arpeggiator", makeArpeggiator},
        {"chord", makeChord},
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
        {"fm", makeFm},
        {"formantFilter", makeFormantFilter},
        {"formantShift", makeFormantShift},
        {"freqShift", makeFreqShift},
        {"gain", makeGain},
        {"gate", makeGate},
        {"granular", makeGranular},
        {"lfo", makeLfo},
        {"limiter", makeLimiter},
        {"loudness", makeLoudness},
        {"macro", makeMacro},
        {"meter", makeMeter},
        {"midiSource", makeMidiSource},
        {"mix", makeMix},
        {"noise", makeNoise},
        {"noteFilter", makeNoteFilter},
        {"oscillator", makeOscillator},
        {"oversample", makeOversample},
        {"pan", makePan},
        {"phaser", makePhaser},
        {"pitchCorrect", makePitchCorrect},
        {"pitchDetect", makePitchDetect},
        {"pitchShift", makePitchShift},
        {"polarity", makePolarity},
        {"random", makeRandom},
        {"reverb", makeReverb},
        {"ringMod", makeRingMod},
        {"rotary", makeRotary},
        {"sampler", makeSampler},
        {"saturator", makeSaturator},
        {"scaleQuantize", makeScaleQuantize},
        {"scope", makeScope},
        {"select", makeSelect},
        {"spectral", makeSpectral},
        {"stepSequencer", makeStepSequencer},
        {"stereo", makeStereo},
        {"transient", makeTransient},
        {"transpose", makeTranspose},
        {"tremolo", makeTremolo},
        {"velocityCurve", makeVelocityCurve},
        {"vibrato", makeVibrato},
        {"voice", makeVoice},
        {"vocoder", makeVocoder},
        {"voices", makeVoices},
        {"waveshaper", makeWaveshaper},
        {"wavetable", makeWavetable},
    };
    for (const auto& [name, make] : makers)
        if (name == type) return make(settings);
    return nullptr;
}

}  // namespace react2ap
