// Creates the DSP code behind a catalog entry.
#pragma once

#include <memory>
#include <string_view>

#include "engine/block.h"

namespace react2ap {

// Null for blocks without an implementation. `settings` must outlive the block.
std::unique_ptr<Block> createBlock(const Node& node, const Settings& settings);
std::unique_ptr<Block> createBlock(std::string_view type, const Settings& settings);

std::unique_ptr<Block> makeAllpass(const Settings& settings);
std::unique_ptr<Block> makeAnalyzer(const Settings& settings);
std::unique_ptr<Block> makeArpeggiator(const Settings& settings);
std::unique_ptr<Block> makeChord(const Settings& settings);
std::unique_ptr<Block> makeChorus(const Settings& settings);
std::unique_ptr<Block> makeComb(const Settings& settings);
std::unique_ptr<Block> makeBitcrusher(const Settings& settings);
std::unique_ptr<Block> makeCompressor(const Settings& settings);
std::unique_ptr<Block> makeConvolution(const Settings& settings);
std::unique_ptr<Block> makeCorrelation(const Settings& settings);
std::unique_ptr<Block> makeCrossover(const Settings& settings);
std::unique_ptr<Block> makeDcBlock(const Settings& settings);
std::unique_ptr<Block> makeDelay(const Settings& settings);
std::unique_ptr<Block> makeDelaySamples(const Settings& settings);
std::unique_ptr<Block> makeDynamicEq(const Settings& settings);
std::unique_ptr<Block> makeEnvelope(const Settings& settings);
std::unique_ptr<Block> makeEnvelopeFollower(const Settings& settings);
std::unique_ptr<Block> makeEq(const Settings& settings);
std::unique_ptr<Block> makeFeedback(const Settings& settings);
std::unique_ptr<Block> makeFilter(const Settings& settings);
std::unique_ptr<Block> makeFlanger(const Settings& settings);
std::unique_ptr<Block> makeFm(const Settings& settings);
std::unique_ptr<Block> makeFormantFilter(const Settings& settings);
std::unique_ptr<Block> makeFormantShift(const Settings& settings);
std::unique_ptr<Block> makeFreqShift(const Settings& settings);
std::unique_ptr<Block> makeGain(const Settings& settings);
std::unique_ptr<Block> makeGate(const Settings& settings);
std::unique_ptr<Block> makeGranular(const Settings& settings);
std::unique_ptr<Block> makeLfo(const Settings& settings);
std::unique_ptr<Block> makeLimiter(const Settings& settings);
std::unique_ptr<Block> makeLoudness(const Settings& settings);
std::unique_ptr<Block> makeMacro(const Settings& settings);
std::unique_ptr<Block> makeMeter(const Settings& settings);
std::unique_ptr<Block> makeMidiSource(const Settings& settings);
std::unique_ptr<Block> makeMix(const Settings& settings);
std::unique_ptr<Block> makeNoise(const Settings& settings);
std::unique_ptr<Block> makeNoteFilter(const Settings& settings);
std::unique_ptr<Block> makeOscillator(const Settings& settings);
std::unique_ptr<Block> makeOversample(const Settings& settings);
std::unique_ptr<Block> makePan(const Settings& settings);
std::unique_ptr<Block> makePhaser(const Settings& settings);
std::unique_ptr<Block> makePitchCorrect(const Settings& settings);
std::unique_ptr<Block> makePitchDetect(const Settings& settings);
std::unique_ptr<Block> makePitchShift(const Settings& settings);
std::unique_ptr<Block> makePolarity(const Settings& settings);
std::unique_ptr<Block> makeRandom(const Settings& settings);
std::unique_ptr<Block> makeReverb(const Settings& settings);
std::unique_ptr<Block> makeRingMod(const Settings& settings);
std::unique_ptr<Block> makeRotary(const Settings& settings);
std::unique_ptr<Block> makeSampler(const Settings& settings);
std::unique_ptr<Block> makeSaturator(const Settings& settings);
std::unique_ptr<Block> makeScaleQuantize(const Settings& settings);
std::unique_ptr<Block> makeScope(const Settings& settings);
std::unique_ptr<Block> makeSelect(const Settings& settings);
std::unique_ptr<Block> makeSpectral(const Settings& settings);
std::unique_ptr<Block> makeStepSequencer(const Settings& settings);
std::unique_ptr<Block> makeStereo(const Settings& settings);
std::unique_ptr<Block> makeTransient(const Settings& settings);
std::unique_ptr<Block> makeTranspose(const Settings& settings);
std::unique_ptr<Block> makeTremolo(const Settings& settings);
std::unique_ptr<Block> makeVelocityCurve(const Settings& settings);
std::unique_ptr<Block> makeVibrato(const Settings& settings);
std::unique_ptr<Block> makeVoice(const Settings& settings);
std::unique_ptr<Block> makeVocoder(const Settings& settings);
std::unique_ptr<Block> makeVoices(const Settings& settings);
std::unique_ptr<Block> makeWaveshaper(const Settings& settings);
std::unique_ptr<Block> makeWavetable(const Settings& settings);

}  // namespace react2ap
