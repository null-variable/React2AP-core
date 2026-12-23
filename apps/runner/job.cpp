// Reads job files.
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string_view>

#include "engine/json.h"
#include "platform/files.h"
#include "render.h"

namespace react2ap {
namespace {

using choc::value::ValueView;

[[noreturn]] void refuse(std::string path, std::string message) {
    throw GraphError{"E_BAD_JOB", std::move(path), std::move(message)};
}

void requireObject(const ValueView& value, const std::string& path) {
    if (!value.isObject()) refuse(path, "Has to be an object");
}

void allow(const ValueView& object, const std::string& path, std::initializer_list<std::string_view> names) {
    for (uint32_t i = 0; i < object.size(); ++i) {
        const std::string name(object.getObjectMemberAt(i).name);
        if (std::find(names.begin(), names.end(), name) == names.end()) refuse(path + name, "Unknown field");
    }
}

std::string text(const ValueView& value, const std::string& path) {
    if (!value.isString() || value.getString().empty()) refuse(path, "Has to be a text that is not empty");
    return std::string(value.getString());
}

double number(const ValueView& value, const std::string& path, double least, double most) {
    const auto found = toMessageValue(value);
    const auto* result = found ? std::get_if<double>(&*found) : nullptr;
    if (!result || *result < least || *result > most)
        refuse(path, "Has to be a number from " + jsonNumber(least) + " to " + jsonNumber(most));
    return *result;
}

int integer(const ValueView& value, const std::string& path, int least, int most) {
    const double result = number(value, path, least, most);
    if (result != std::trunc(result)) refuse(path, "Has to be a whole number");
    return static_cast<int>(result);
}

MessageValue parameterValue(const ValueView& value, const std::string& path) {
    auto found = toMessageValue(value);
    if (!found) refuse(path, "Has to be a number, a boolean or the name of an option");
    return std::move(*found);
}

Signal readSignal(const ValueView& value) {
    requireObject(value, "input");
    allow(value, "input.", {"signal", "frequency", "seconds", "level"});
    Signal signal;
    const auto kind = value.hasObjectMember("signal") ? text(value["signal"], "input.signal") : "";
    if (kind == "sine") signal.kind = SignalKind::sine;
    else if (kind == "noise") signal.kind = SignalKind::noise;
    else if (kind == "impulse") signal.kind = SignalKind::impulse;
    else if (kind == "silence") signal.kind = SignalKind::silence;
    else refuse("input.signal", "Has to be sine, noise, impulse or silence");
    if (!value.hasObjectMember("seconds")) refuse("input.seconds", "Missing");
    signal.seconds = number(value["seconds"], "input.seconds", 0.001, 600);
    if (value.hasObjectMember("frequency")) signal.frequency = number(value["frequency"], "input.frequency", 0.01, 384000);
    if (value.hasObjectMember("level")) signal.level = number(value["level"], "input.level", -200, 24);
    return signal;
}

template <typename Use>
void forEachMember(const ValueView& root, const char* name, Use&& use) {
    if (!root.hasObjectMember(name)) return;
    const auto object = root[name];
    requireObject(object, name);
    for (uint32_t i = 0; i < object.size(); ++i) {
        const auto member = object.getObjectMemberAt(i);
        const std::string id(member.name);
        use(id, member.value, std::string(name) + "." + id);
    }
}

RenderJob readJob(const ValueView& root, const std::filesystem::path& folder) {
    requireObject(root, "");
    allow(root, "", {"graph", "bundle", "output", "input", "sampleRate", "blockSize", "parameters", "automation", "midi",
                     "resources", "state", "saveState"});
    for (const char* name : {"graph", "output", "input"})
        if (!root.hasObjectMember(name)) refuse(name, "Missing");
    const auto path = [&](const ValueView& value, const std::string& where) { return folder / fromUtf8(text(value, where)); };

    RenderJob job;
    job.graph = path(root["graph"], "graph");
    job.bundle = root.hasObjectMember("bundle") ? path(root["bundle"], "bundle") : job.graph.parent_path();
    job.output = path(root["output"], "output");
    if (root.hasObjectMember("state")) job.state = path(root["state"], "state");
    if (root.hasObjectMember("saveState")) job.saveState = path(root["saveState"], "saveState");
    if (root["input"].isString()) job.input = path(root["input"], "input");
    else job.input = readSignal(root["input"]);
    if (root.hasObjectMember("sampleRate")) job.sampleRate = integer(root["sampleRate"], "sampleRate", 8000, 768000);
    if (root.hasObjectMember("blockSize")) job.blockSize = integer(root["blockSize"], "blockSize", 1, 65536);

    forEachMember(root, "parameters", [&](const std::string& id, const ValueView& value, const std::string& where) {
        job.parameters[id] = parameterValue(value, where);
    });
    forEachMember(root, "automation", [&](const std::string& id, const ValueView& points, const std::string& where) {
        if (!points.isArray() || points.size() == 0) refuse(where, "Has to be a list of [seconds, value]");
        auto& track = job.automation[id];
        for (uint32_t i = 0; i < points.size(); ++i) {
            const auto at = where + "[" + std::to_string(i) + "]";
            const auto point = points[i];
            if (!point.isArray() || point.size() != 2) refuse(at, "Has to be [seconds, value]");
            const double seconds = number(point[0], at, 0, 600);
            if (!track.empty() && seconds < track.back().seconds) refuse(at, "The points have to be in the order of time");
            track.push_back({seconds, parameterValue(point[1], at)});
        }
    });
    forEachMember(root, "resources", [&](const std::string& id, const ValueView& value, const std::string& where) {
        job.resources[id] = path(value, where);
    });
    if (root.hasObjectMember("midi")) {
        const auto events = root["midi"];
        if (!events.isArray()) refuse("midi", "Has to be a list");
        for (uint32_t i = 0; i < events.size(); ++i) {
            const auto at = "midi[" + std::to_string(i) + "]";
            std::string problem;
            const auto event = toTimedMidi(events[i], problem);
            if (!event) refuse(at, problem);
            if (event->seconds > 600) refuse(at, "Later than 600 seconds");
            job.midi.push_back(*event);
        }
    }
    return job;
}

}  // namespace

std::optional<RenderJob> readJob(const std::filesystem::path& file, std::vector<GraphError>& errors) {
    const auto bytes = readBytes(file);
    if (!bytes) {
        errors.push_back({"E_IO", "", "Cannot read " + toUtf8(file)});
        return {};
    }
    std::string message;
    const auto parsed = parseJson({reinterpret_cast<const char*>(bytes->data()), bytes->size()}, message);
    if (!parsed) {
        errors.push_back({"E_BAD_JOB", "", message});
        return {};
    }
    try {
        return readJob(parsed->getView(), file.parent_path());
    } catch (const GraphError& error) {
        errors.push_back(error);
        return {};
    }
}

}  // namespace react2ap
