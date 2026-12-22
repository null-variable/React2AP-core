// Current parameter values, and how they move over time on the audio thread.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <vector>

#include "engine/graph.h"

namespace react2ap {

struct ParameterEvent {
    int offset = 0;  // Samples from the start of the buffer. Events are sorted by offset.
    size_t parameter = 0;  // Index in Graph::parameters.
    double value = 0;  // In the parameter's own unit.
};

// Limits a value to the parameter's range and to its steps.
double constrainValue(const Parameter& parameter, double value);

class ParameterStore {
public:
    explicit ParameterStore(const std::vector<Parameter>& parameters);

    // Any thread. Values that are not finite are ignored.
    void set(size_t index, double value);
    double get(size_t index) const { return tracks[index].shared.load(std::memory_order_relaxed); }
    // Message thread. Sets every parameter, in the order of the graph. The audio thread takes all of the
    // values in the same buffer and jumps to them without smoothing.
    void restore(std::span<const double> values);
    // True when a parameter that changes latency no longer has the value it had at activation.
    bool needsRestart() const;

    // Message thread, while inactive. Jumps to the current values.
    void prepare(double sampleRate, int maxFrames);

    // Audio thread. A buffer is handled in chunks: within a chunk no switch changes, and every float
    // is either at rest or moving throughout. The caller runs begin, reads switches, then extend.
    void beginBuffer(std::span<const ParameterEvent> events);
    void begin(int offset);
    // Returns the chunk's length. It ends at `limit` or earlier.
    int extend(int offset, int limit);
    void endBuffer();
    // Ends all movements at their targets and starts the grid again. Between buffers.
    void reset();

    int phase() const { return chunkPhase; }
    bool isMoving(size_t index) const { return tracks[index].ramping; }
    double current(size_t index) const { return tracks[index].to; }
    // While moving: the value at each grid point around the chunk.
    std::span<const double> points(size_t index) const { return {tracks[index].points.data(), pointCount}; }

private:
    struct Track {
        const Parameter* spec = nullptr;
        std::atomic<double> shared{0};
        double loaded = 0;    // Read from `shared`, but not known to be complete yet.
        double seen = 0;      // The last value taken from `shared`.
        double target = 0;    // Where to go from the next grid point on.
        double goal = 0;      // Where the current ramp ends.
        double from = 0, to = 0;  // The values at the grid points around the current sample.
        double position = 0;  // `to`, in the domain the ramp is linear in.
        int rampTicks = 0;    // 0 for values that jump.
        int ticksLeft = 0;
        bool ramping = false;
        bool jumps = false;  // Reaches the target at the next grid point.
        std::vector<double> points;

        void tick();
        bool isPending() const { return target != goal; }
        // Whether the next grid point starts or ends a movement, or flips a switch.
        bool changesNext() const {
            return jumps || rampTicks == 0 ? isPending() || ramping : ramping != (isPending() || ticksLeft > 0);
        }
    };

    void takeShared();
    void applyEvents(int until);

    std::deque<Track> tracks;  // Atomics cannot move, which rules out a vector.
    std::atomic<uint32_t> generation{0};  // Goes up before and after a restore, so odd means unfinished.
    uint32_t seenGeneration = 0;
    std::span<const ParameterEvent> pendingEvents;
    size_t pointCount = 0;
    int chunkPhase = 0;  // Of the chunk's first sample.
    int nextPhase = 0;
};

}  // namespace react2ap
