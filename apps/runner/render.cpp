#include "render.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <numbers>
#include <random>
#include <span>

#define DR_WAV_NO_STDIO
#include <dr_wav.h>

#include "blocks/loudness/measure.h"
#include "engine/block_library.h"
#include "engine/engine.h"
#include "engine/json.h"
#include "engine/parameter_text.h"
#include "engine/session.h"
#include "platform/files.h"
#include "resources/impulse.h"

namespace react2ap {
namespace {

constexpr double maxInputSeconds = 600;
constexpr double tempo = 120;

using Channels = std::vector<std::vector<float>>;

struct TimedValue {
    int64_t time = 0;  // In samples.
    size_t parameter = 0;
    double value = 0;
};

[[noreturn]] void refuse(const char* code, std::string path, std::string message) {
    throw GraphError{code, std::move(path), std::move(message)};
}

double toDb(double level) { return level > 0 ? std::max<double>(silentDecibels, 20 * std::log10(level)) : silentDecibels; }

Channels makeSignal(const Signal& signal, int sampleRate, size_t channelCount) {
    const auto length = static_cast<size_t>(std::max<long long>(1, std::llround(signal.seconds * sampleRate)));
    const double peak = std::pow(10, signal.level / 20);
    Channels out(channelCount, std::vector<float>(length));
    std::mt19937 random(1);  // The standard fixes its numbers, so the noise is the same everywhere.
    for (auto& channel : out) {
        switch (signal.kind) {
            case SignalKind::silence: break;
            case SignalKind::impulse: channel[0] = static_cast<float>(peak); break;
            case SignalKind::sine:
                for (size_t i = 0; i < length; ++i) {
                    const double turns = signal.frequency * static_cast<double>(i) / sampleRate;
                    channel[i] = static_cast<float>(peak * std::sin(2 * std::numbers::pi * (turns - std::floor(turns))));
                }
                break;
            case SignalKind::noise:
                for (auto& sample : channel) sample = static_cast<float>(peak * (random() / 2147483647.5 - 1));
                break;
        }
    }
    return out;
}

Channels readInput(const std::filesystem::path& file, int sampleRate, size_t channelCount) {
    const auto bytes = readBytes(file);
    if (!bytes) refuse("E_IO", "input", "Cannot read " + toUtf8(file));
    std::string message;
    const auto sound = decodeImpulse(*bytes, message, maxInputSeconds);
    if (!sound) refuse("E_IO", "input", message);
    if (sound->shortened) refuse("E_TOO_LARGE", "input", "The file is longer than 600 seconds");

    auto out = sound->channels;
    if (sound->sampleRate != sampleRate)
        for (auto& channel : out) {
            const double length = std::ceil(static_cast<double>(channel.size()) * sampleRate / sound->sampleRate);
            channel = resample(channel, sound->sampleRate, sampleRate, static_cast<size_t>(length));
        }
    if (out.size() < channelCount) out.push_back(out[0]);
    if (out.size() > channelCount && channelCount == 1) {
        for (size_t i = 0; i < out[0].size(); ++i) out[0][i] = (out[0][i] + out[1][i]) / 2;
        out.resize(1);
    }
    return out;
}

double valueOf(const Parameter& parameter, const MessageValue& value, const std::string& path) {
    const auto found = valueFromJson(parameter, value);
    if (!found) refuse("E_BAD_JOB", path, "The value does not fit the parameter");
    const bool hasRange = parameter.type == ParamType::float_ || parameter.type == ParamType::int_;
    if (hasRange && (*found < parameter.min || *found > parameter.max))
        refuse("E_BAD_JOB", path, "Has to be from " + jsonNumber(parameter.min) + " to " + jsonNumber(parameter.max));
    return *found;
}

size_t findParameter(const Graph& graph, const std::string& id, const std::string& path) {
    const auto* found = graph.findParameter(id);
    if (!found) refuse("E_UNKNOWN_PARAM", path, "There is no such parameter");
    return static_cast<size_t>(found - graph.parameters.data());
}

// Sets the starting values and returns the changes after them. Like in a host, a float moves in a
// straight line on its own scale from point to point, and everything else jumps.
std::vector<TimedValue> applyParameters(Engine& engine, const RenderJob& job, int64_t length) {
    const auto& graph = engine.graph();
    for (const auto& [id, value] : job.parameters) {
        const auto path = "parameters." + id;
        const auto index = findParameter(graph, id, path);
        engine.parameters().set(index, valueOf(graph.parameters[index], value, path));
    }

    std::vector<TimedValue> changes;
    for (const auto& [id, points] : job.automation) {
        const auto path = "automation." + id;
        const auto index = findParameter(graph, id, path);
        const auto& parameter = graph.parameters[index];
        if (!parameter.automatable) refuse("E_BAD_JOB", path, "The parameter cannot be automated");
        if (parameter.changesLatency) refuse("E_BAD_JOB", path, "The parameter changes the latency, so it has to stay the same");

        double before = 0;
        int64_t beforeTime = 0;
        for (size_t i = 0; i < points.size(); ++i) {
            const double value = valueOf(parameter, points[i].value, path + "[" + std::to_string(i) + "]");
            const int64_t time = std::llround(points[i].seconds * job.sampleRate);
            if (i == 0) {
                engine.parameters().set(index, value);
            } else if (parameter.type == ParamType::float_ && value != before) {
                const double from = toNormalized(parameter, before), to = toNormalized(parameter, value);
                const int64_t first = (beforeTime / controlInterval + 1) * controlInterval;
                for (int64_t t = first; t < std::min(time, length); t += controlInterval) {
                    const double part = static_cast<double>(t - beforeTime) / static_cast<double>(time - beforeTime);
                    changes.push_back({t, index, fromNormalized(parameter, from + (to - from) * part)});
                }
            }
            changes.push_back({time, index, value});
            before = value;
            beforeTime = time;
        }
    }
    std::stable_sort(changes.begin(), changes.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    return changes;
}

void loadState(Session& session, const std::filesystem::path& file) {
    const auto bytes = readBytes(file);
    if (!bytes) refuse("E_IO", "state", "Cannot read " + toUtf8(file));
    std::string message;
    if (!session.restore(*bytes, message)) refuse("E_BAD_JOB", "state", message);
}

void saveState(Session& session, const std::filesystem::path& file) {
    const auto bytes = session.save();
    if (!bytes) refuse("E_TOO_LARGE", "saveState", "The state is too long to save");
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes->data()), static_cast<std::streamsize>(bytes->size()));
    out.close();
    if (!out) refuse("E_IO", "saveState", "Cannot write " + toUtf8(file));
}

void loadResources(Session& session, const Graph& graph, const RenderJob& job) {
    for (const auto& [id, file] : job.resources) {
        const auto path = "resources." + id;
        if (!graph.findResource(id)) refuse("E_BAD_JOB", path, "There is no such resource");
        if (!session.chooseFile(id, file)) refuse("E_BAD_JOB", path, "The file of this resource cannot be chosen");
    }
    session.finishLoading();
    for (size_t i = 0; i < graph.resources.size(); ++i) {
        const auto path = "resources." + graph.resources[i].id;
        if (session.status(i) == ResourceStatus::missing) refuse("E_IO", path, "Cannot read the file");
        if (session.status(i) == ResourceStatus::failed) refuse("E_IO", path, session.problem(i));
    }
}

double integratedLoudness(const Channels& channels, int sampleRate) {
    const auto stepFrames = static_cast<size_t>(std::lround(sampleRate * stepSeconds));
    std::vector<double> powers(channels[0].size() / stepFrames);
    for (const auto& channel : channels) {
        KWeighting filter(sampleRate);
        for (size_t i = 0; i < powers.size() * stepFrames; ++i) {
            const double weighted = filter.next(static_cast<double>(channel[i]));
            powers[i / stepFrames] += weighted * weighted / static_cast<double>(stepFrames);
        }
    }
    IntegratedLoudness loudness;
    loudness.prepare();
    for (size_t end = momentarySteps; end <= powers.size(); end += gateSteps) {
        double sum = 0;
        for (size_t i = end - momentarySteps; i < end; ++i) sum += powers[i];
        loudness.add(sum / static_cast<double>(momentarySteps));
    }
    return loudness.value();
}

void measureLevels(Rendering& rendering) {
    double peak = 0, sum = 0;
    size_t count = 0;
    for (const auto& channel : rendering.channels) {
        for (const float sample : channel) {
            const auto level = static_cast<double>(sample);
            peak = std::max(peak, std::fabs(level));
            sum += level * level;
        }
        count += channel.size();
    }
    rendering.peakDb = toDb(peak);
    rendering.rmsDb = toDb(std::sqrt(sum / static_cast<double>(count)));
    rendering.lufs = integratedLoudness(rendering.channels, rendering.sampleRate);
}

Rendering run(Engine& engine, const RenderJob& job, const Channels& input, const std::vector<TimedValue>& changes) {
    const auto& graph = engine.graph();
    const auto length = static_cast<int64_t>(input.empty() ? 0 : input[0].size());
    std::vector<TimedMidi> midi = job.midi;
    std::stable_sort(midi.begin(), midi.end(), [](const auto& a, const auto& b) { return a.seconds < b.seconds; });
    const auto timeOf = [&](const TimedMidi& event) { return static_cast<int64_t>(std::llround(event.seconds * job.sampleRate)); };

    Rendering out;
    out.sampleRate = job.sampleRate;
    std::vector<HostInput> inputs;
    std::vector<HostOutput> outputs;
    size_t mainInput = 0, mainOutput = 0;
    bool hasInput = false, hasOutput = false;
    for (const auto& bus : graph.buses) {
        if (bus.kind != PortKind::audio) continue;
        if (bus.isInput) {
            if (bus.main) mainInput = inputs.size(), hasInput = true;
            inputs.emplace_back();  // Side-chain inputs stay unconnected.
        } else {
            if (bus.main) {
                mainOutput = outputs.size(), hasOutput = true;
                out.channels.assign(static_cast<size_t>(bus.channels), std::vector<float>(static_cast<size_t>(length)));
            }
            outputs.emplace_back();
        }
    }
    if (!hasOutput) refuse("E_BAD_JOB", "graph", "The plugin has no main audio output");

    engine.activate(job.sampleRate, job.blockSize);
    out.latency = engine.latencySamples();
    std::vector<ParameterEvent> events;
    std::vector<MidiEvent> notes;
    size_t nextChange = 0, nextNote = 0;
    for (int64_t start = 0; start < length;) {
        int64_t end = std::min(length, start + job.blockSize);
        // More MIDI than the engine takes at once makes the buffer shorter.
        if (midi.size() - nextNote > maxMidiEvents) end = std::min(end, timeOf(midi[nextNote + maxMidiEvents]));
        if (end <= start) refuse("E_TOO_LARGE", "midi", "More than " + std::to_string(maxMidiEvents) + " events at the same time");

        events.clear();
        for (; nextChange < changes.size() && changes[nextChange].time < end; ++nextChange) {
            const auto& change = changes[nextChange];
            events.push_back({static_cast<int>(change.time - start), change.parameter, change.value});
        }
        notes.clear();
        for (; nextNote < midi.size() && timeOf(midi[nextNote]) < end; ++nextNote)
            notes.push_back({static_cast<int>(timeOf(midi[nextNote]) - start), midi[nextNote].bytes});
        for (size_t c = 0; hasInput && c < input.size(); ++c) inputs[mainInput].channels[c] = input[c].data() + start;
        for (size_t c = 0; c < out.channels.size(); ++c) outputs[mainOutput].channels[c] = out.channels[c].data() + start;

        ProcessData data;
        data.inputs = inputs;
        data.outputs = outputs;
        data.events = events;
        data.frames = static_cast<int>(end - start);
        data.tempo = tempo;
        data.offline = true;
        data.beat = static_cast<double>(start) / job.sampleRate * tempo / 60;
        data.midi = notes;
        engine.process(data);
        start = end;
    }
    if (const auto tail = engine.tailSamples(); tail != infiniteTail) out.tail = tail;
    engine.deactivate();
    measureLevels(out);
    return out;
}

Rendering renderGraph(Graph graph, const RenderJob& job, std::vector<GraphError>& errors) {
    size_t channelCount = 1;  // Without an input, the job's input still sets the length.
    bool takesMidi = false;
    for (const auto& bus : graph.buses) {
        if (bus.isInput && bus.kind == PortKind::midi) takesMidi = true;
        if (bus.isInput && bus.kind == PortKind::audio && bus.main) channelCount = static_cast<size_t>(bus.channels);
    }
    if (!job.midi.empty() && !takesMidi) refuse("E_BAD_JOB", "midi", "The plugin has no MIDI input");

    const auto engine = Engine::create(std::move(graph), errors);
    if (!engine) throw errors;
    const auto* signal = std::get_if<Signal>(&job.input);
    const auto input = signal ? makeSignal(*signal, job.sampleRate, channelCount)
                              : readInput(std::get<std::filesystem::path>(job.input), job.sampleRate, channelCount);
    Session session(*engine, job.bundle);
    if (job.state) loadState(session, *job.state);
    loadResources(session, engine->graph(), job);
    const auto changes = applyParameters(*engine, job, static_cast<int64_t>(input[0].size()));
    if (job.saveState) saveState(session, *job.saveState);
    return run(*engine, job, input, changes);
}

}  // namespace

std::optional<Rendering> render(const RenderJob& job, std::vector<GraphError>& errors) {
    const auto bytes = readBytes(job.graph);
    if (!bytes) {
        errors.push_back({"E_IO", "graph", "Cannot read " + toUtf8(job.graph)});
        return {};
    }
    const auto before = errors.size();
    auto library = loadOwnBlocks(job.graph.parent_path(), errors);
    if (errors.size() != before) return {};
    auto parsed = parseGraph({reinterpret_cast<const char*>(bytes->data()), bytes->size()}, std::move(library));
    if (!parsed.graph) {
        errors.insert(errors.end(), parsed.errors.begin(), parsed.errors.end());
        return {};
    }
    std::vector<GraphError> unsupported;
    try {
        return renderGraph(std::move(*parsed.graph), job, unsupported);
    } catch (const GraphError& error) {
        errors.push_back(error);
    } catch (const std::vector<GraphError>& found) {
        errors.insert(errors.end(), found.begin(), found.end());
    }
    return {};
}

bool writeWav(const std::filesystem::path& file, const Rendering& rendering) {
    const size_t channelCount = rendering.channels.size(), length = rendering.channels[0].size();
    std::vector<float> samples(channelCount * length);
    for (size_t c = 0; c < channelCount; ++c)
        for (size_t i = 0; i < length; ++i) samples[i * channelCount + c] = rendering.channels[c][i];

    drwav_data_format format{};
    format.container = drwav_container_riff;
    format.format = DR_WAVE_FORMAT_IEEE_FLOAT;
    format.channels = static_cast<drwav_uint32>(channelCount);
    format.sampleRate = static_cast<drwav_uint32>(rendering.sampleRate);
    format.bitsPerSample = 32;
    void* data = nullptr;
    size_t size = 0;
    drwav wav;
    if (!drwav_init_memory_write(&wav, &data, &size, &format, nullptr)) return false;
    const bool isWhole = drwav_write_pcm_frames(&wav, length, samples.data()) == length;
    drwav_uninit(&wav);
    std::ofstream out(file, std::ios::binary);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    out.close();
    drwav_free(data, nullptr);
    return isWhole && out.good();
}

}  // namespace react2ap
