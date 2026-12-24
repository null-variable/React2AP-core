#include <algorithm>

#include "blocks/registry.h"

namespace react2ap {
namespace {

// In the order of the catalog.
enum class Kind { pitch, velocity, releaseVelocity, gate, pressure, timbre, random };

class VoiceSource final : public Block {
public:
    explicit VoiceSource(const Settings& settings)
        : kind(static_cast<Kind>(static_cast<int>(settings["source"].value()))) {}

    void prepare(const PrepareInfo& info) override { voice = info.voice; }
    void reset() override {}
    void process(const ProcessArgs&) override {}

    double modValue(const ModPoint& point) override {
        switch (kind) {
            case Kind::pitch: return std::clamp((point.pitch - 60) / 60, -1.0, 1.0);
            case Kind::velocity: return voice->velocity;
            case Kind::releaseVelocity: return voice->releaseVelocity;
            case Kind::gate: return voice->gate;
            case Kind::pressure: return voice->pressure;
            case Kind::timbre: return voice->timbre;
            case Kind::random: return voice->random;
        }
        return 0;
    }

private:
    const Kind kind;
    const Voice* voice = nullptr;
};

}  // namespace

std::unique_ptr<Block> makeVoice(const Settings& settings) { return std::make_unique<VoiceSource>(settings); }

}  // namespace react2ap
