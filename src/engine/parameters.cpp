#include "engine/parameters.h"

#include <algorithm>
#include <cmath>

#include "engine/block.h"

namespace react2ap {
namespace {

// Log parameters move evenly in pitch, everything else evenly in value.
double toRampDomain(const Parameter& parameter, double value) {
    return parameter.scale.kind == ScaleKind::log ? std::log(value) : value;
}

double fromRampDomain(const Parameter& parameter, double position) {
    return parameter.scale.kind == ScaleKind::log ? std::exp(position) : position;
}

}  // namespace

double constrainValue(const Parameter& parameter, double value) {
    switch (parameter.type) {
        case ParamType::bool_: return value >= 0.5 ? 1 : 0;
        case ParamType::choice:
            return std::clamp(std::round(value), 0.0, static_cast<double>(parameter.options.size()) - 1);
        case ParamType::int_: return std::clamp(std::round(value), parameter.min, parameter.max);
        case ParamType::float_: break;
    }
    if (parameter.step > 0)
        value = parameter.min + std::round((value - parameter.min) / parameter.step) * parameter.step;
    // In the precision of the state file, so that saving and loading changes nothing.
    return static_cast<float>(std::clamp(value, parameter.min, parameter.max));
}

ParameterStore::ParameterStore(const std::vector<Parameter>& parameters) {
    for (const auto& parameter : parameters) {
        auto& track = tracks.emplace_back();
        track.spec = &parameter;
        track.shared.store(constrainValue(parameter, parameter.defaultValue), std::memory_order_relaxed);
    }
}

void ParameterStore::set(size_t index, double value) {
    if (!std::isfinite(value)) return;
    auto& track = tracks[index];
    track.shared.store(constrainValue(*track.spec, value), std::memory_order_relaxed);
}

void ParameterStore::restore(std::span<const double> values) {
    generation.fetch_add(1, std::memory_order_relaxed);
    // With release, whoever sees one of the values also sees that the generation is odd.
    for (size_t i = 0; i < tracks.size(); ++i)
        if (std::isfinite(values[i]))
            tracks[i].shared.store(constrainValue(*tracks[i].spec, values[i]), std::memory_order_release);
    generation.fetch_add(1, std::memory_order_release);
}

bool ParameterStore::needsRestart() const {
    // The audio thread never writes the target of these tracks, so reading it here is safe.
    return std::any_of(tracks.begin(), tracks.end(), [](const Track& track) {
        return track.spec->changesLatency && track.shared.load(std::memory_order_relaxed) != track.target;
    });
}

void ParameterStore::prepare(double sampleRate, int maxFrames) {
    // A chunk can start and end in the middle of a segment, and has one more point than segments.
    const auto maxPoints = static_cast<size_t>(maxFrames / controlInterval + 3);
    for (auto& track : tracks) {
        const auto& spec = *track.spec;
        const double value = track.shared.load(std::memory_order_relaxed);
        track.seen = track.target = track.goal = track.from = track.to = value;
        track.position = toRampDomain(spec, value);
        track.rampTicks = 0;
        if (spec.type == ParamType::float_ && spec.smoothingMs > 0)
            track.rampTicks =
                std::max(1, static_cast<int>(std::lround(spec.smoothingMs * sampleRate / 1000 / controlInterval)));
        track.ticksLeft = 0;
        track.ramping = track.jumps = false;
        track.points.assign(maxPoints, value);
    }
    seenGeneration = generation.load(std::memory_order_acquire);
    pendingEvents = {};
    pointCount = 0;
    chunkPhase = nextPhase = 0;
}

void ParameterStore::beginBuffer(std::span<const ParameterEvent> events) {
    pendingEvents = events;
    takeShared();
}

void ParameterStore::takeShared() {
    // During a restore the values stay as they are until the next buffer.
    const auto before = generation.load(std::memory_order_acquire);
    if (before % 2 != 0) return;
    for (auto& track : tracks) track.loaded = track.shared.load(std::memory_order_acquire);
    if (generation.load(std::memory_order_relaxed) != before) return;

    const bool restored = before != seenGeneration;
    seenGeneration = before;
    for (auto& track : tracks) {
        if (track.spec->changesLatency) continue;  // Keeps its value until the next activation.
        if (restored) track.jumps = true;
        if (track.loaded != track.seen) track.seen = track.target = track.loaded;
    }
}

void ParameterStore::begin(int offset) {
    chunkPhase = nextPhase;
    if (chunkPhase == 0) {
        applyEvents(offset);
        for (auto& track : tracks) track.tick();
    }
    for (auto& track : tracks) {
        if (!track.ramping) continue;
        track.points[0] = track.from;
        track.points[1] = track.to;
    }
    pointCount = 2;
}

int ParameterStore::extend(int offset, int limit) {
    int end = std::min(limit, offset + controlInterval - chunkPhase);
    // While end is below the limit it lies on a grid point.
    while (end < limit) {
        applyEvents(end);
        if (std::any_of(tracks.begin(), tracks.end(), [](const Track& track) { return track.changesNext(); })) break;
        for (auto& track : tracks) {
            track.tick();
            if (track.ramping) track.points[pointCount] = track.to;
        }
        ++pointCount;
        end = std::min(limit, end + controlInterval);
    }
    nextPhase = (chunkPhase + end - offset) % controlInterval;
    return end - offset;
}

void ParameterStore::endBuffer() {
    // Events after the last grid point take effect at the first one of the next buffer.
    if (!pendingEvents.empty()) applyEvents(pendingEvents.back().offset);
    pendingEvents = {};
}

void ParameterStore::reset() {
    for (auto& track : tracks) {
        track.goal = track.from = track.to = track.target;
        track.position = toRampDomain(*track.spec, track.target);
        track.ticksLeft = 0;
        track.ramping = track.jumps = false;
    }
    pointCount = 0;
    chunkPhase = nextPhase = 0;
}

void ParameterStore::applyEvents(int until) {
    while (!pendingEvents.empty() && pendingEvents.front().offset <= until) {
        const auto event = pendingEvents.front();
        pendingEvents = pendingEvents.subspan(1);
        if (!std::isfinite(event.value)) continue;
        auto& track = tracks[event.parameter];
        const double value = constrainValue(*track.spec, event.value);
        track.shared.store(value, std::memory_order_relaxed);
        if (!track.spec->changesLatency) track.seen = track.target = value;
    }
}

// Moves to the next grid point.
void ParameterStore::Track::tick() {
    from = to;
    if (jumps || rampTicks == 0) {
        goal = from = to = target;
        position = toRampDomain(*spec, target);
        ticksLeft = 0;
        ramping = jumps = false;
        return;
    }
    if (isPending()) {
        goal = target;
        ticksLeft = rampTicks;
    }
    ramping = ticksLeft > 0;
    if (!ramping) return;
    const double end = toRampDomain(*spec, goal);
    position += (end - position) / ticksLeft;
    if (--ticksLeft == 0) {
        position = end;
        to = goal;  // Exact, without the rounding of the log domain.
    } else {
        to = fromRampDomain(*spec, position);
    }
}

}  // namespace react2ap
