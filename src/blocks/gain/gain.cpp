#include <cmath>

#include "blocks/registry.h"

namespace react2ap {
namespace {

float toGain(double db) { return db <= -120 ? 0.0f : static_cast<float>(std::pow(10.0, db / 20)); }

class Gain final : public Block {
public:
    explicit Gain(const Settings& settings) : db(settings["db"]) {}

    void prepare(const PrepareInfo&) override { reset(); }

    void reset() override {
        cachedDb = db.value();
        cachedGain = toGain(cachedDb);
    }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        if (!db.moving) {
            if (db.value() != cachedDb) reset();
            for (size_t c = 0; c < static_cast<size_t>(args.output().channelCount); ++c) {
                const float* in = input.channels[c];
                float* out = args.output().channels[c];
                if (cachedGain == 1.0f) {
                    if (in != out) std::copy_n(in, args.frames, out);
                    continue;
                }
                for (int i = 0; i < args.frames; ++i) out[i] = in[i] * cachedGain;
            }
            return;
        }
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            const float start = toGain(db.segmentStart(segment));
            const float change = toGain(db.segmentEnd(segment)) - start;
            for (size_t c = 0; c < static_cast<size_t>(args.output().channelCount); ++c)
                for (int i = 0; i < count; ++i) {
                    const float t = static_cast<float>(phase + i) / static_cast<float>(controlInterval);
                    args.output().channels[c][first + i] = input.channels[c][first + i] * (start + change * t);
                }
        });
    }

private:
    const Setting& db;
    double cachedDb = 0;
    float cachedGain = 1;
};

}  // namespace

std::unique_ptr<Block> makeGain(const Settings& settings) { return std::make_unique<Gain>(settings); }

}  // namespace react2ap
