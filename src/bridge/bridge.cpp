#include "bridge/bridge.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <span>
#include <utility>

#include "choc/memory/choc_Base64.h"
#include "engine/parameter_text.h"

namespace react2ap {
namespace {

constexpr int maxUnansweredFrames = 2;
constexpr std::string_view streamTopic = "stream:";
constexpr std::string_view transportTopic = "transport", positionTopic = "transport.position", midiTopic = "midi";

constexpr const char* typeNames[] = {"float", "int", "bool", "choice"};
constexpr const char* scaleNames[] = {"linear", "log", "skew"};
constexpr const char* pluginKindNames[] = {"effect", "instrument", "midi"};
constexpr const char* resourceKindNames[] = {"impulse", "sample", "wavetable"};
constexpr const char* statusNames[] = {"empty", "loading", "ready", "missing", "failed"};
constexpr const char* streamKindNames[] = {"spectrum", "meter", "waveform", "correlation", "modValue"};

#if defined(__APPLE__)
constexpr const char* osName = "macos";
#elif defined(_WIN32)
constexpr const char* osName = "windows";
#else
constexpr const char* osName = "linux";
#endif

template <typename Enum, size_t size>
std::string nameOf(const char* const (&names)[size], Enum value) {
    return jsonString(names[static_cast<size_t>(value)]);
}

std::string textOrNull(const std::string& text) { return text.empty() ? "null" : jsonString(text); }

// Separates the items of a JSON list.
void append(std::string& list, const std::string& item) {
    if (!list.empty()) list += ',';
    list += item;
}

std::string message(std::string_view type, const std::string& fields) {
    return R"({"v":)" + std::to_string(protocolMajor) + R"(,"t":)" + jsonString(type) + "," + fields + "}";
}

static_assert(std::endian::native == std::endian::little, "The screen expects little endian numbers");

std::string packed(const std::vector<float>& numbers) {
    return R"({"f32":")" + choc::base64::encodeToString(numbers.data(), numbers.size() * sizeof(float)) + "\"}";
}

std::string perChannel(const std::array<float, 2>& values, int channels) {
    std::string list;
    for (size_t c = 0; c < static_cast<size_t>(channels); ++c) append(list, jsonNumber(values[c]));
    return "[" + list + "]";
}

std::string boolOrNull(std::optional<bool> value) { return !value ? "null" : *value ? "true" : "false"; }
std::string numberOrNull(std::optional<double> value) { return value ? jsonNumber(*value) : "null"; }

std::string positionJson(const Transport& transport) {
    return R"("beats":)" + numberOrNull(transport.beats) + R"(,"seconds":)" + numberOrNull(transport.seconds);
}

std::string transportJson(const Transport& transport) {
    const auto& signature = transport.timeSignature;
    const auto& loop = transport.loop;
    return R"({"playing":)" + boolOrNull(transport.playing) + R"(,"recording":)" + boolOrNull(transport.recording) +
           R"(,"bpm":)" + numberOrNull(transport.tempo) + R"(,"timeSignature":)" +
           (signature ? "[" + std::to_string((*signature)[0]) + "," + std::to_string((*signature)[1]) + "]" : "null") +
           R"(,"loop":)" +
           (loop ? R"({"start":)" + jsonNumber((*loop)[0]) + R"(,"end":)" + jsonNumber((*loop)[1]) + "}" : "null") + "," +
           positionJson(transport) + "}";
}

// The position changes all the time, so it does not count.
bool isSameState(const Transport& a, const Transport& b) {
    return a.playing == b.playing && a.recording == b.recording && a.tempo == b.tempo &&
           a.timeSignature == b.timeSignature && a.loop == b.loop;
}

std::string presetJson(const Preset& preset) {
    return R"({"id":)" + jsonString(preset.id()) + R"(,"name":)" + jsonString(preset.name) + R"(,"source":)" +
           (preset.source == PresetSource::factory ? R"("factory"})" : R"("user"})");
}

struct StreamWriter {
    std::string operator()(const SpectrumData& data) const { return packed(data.decibels); }
    std::string operator()(const MeterData& data) const {
        return R"({"peak":)" + perChannel(data.peak, data.channels) + R"(,"rms":)" + perChannel(data.rms, data.channels) + "}";
    }
    std::string operator()(const ReductionData& data) const {
        return R"({"reduction":)" + perChannel(data.decibels, data.channels) + "}";
    }
    std::string operator()(const LoudnessData& data) const {
        return R"({"momentary":)" + jsonNumber(data.momentary) + R"(,"shortTerm":)" + jsonNumber(data.shortTerm) +
               R"(,"integrated":)" + jsonNumber(data.integrated) + "}";
    }
    std::string operator()(const WaveformData& data) const {
        std::string list;
        for (const auto& channel : data.channels) append(list, packed(channel));
        return "[" + list + "]";
    }
    std::string operator()(const CorrelationData& data) const {
        return R"({"value":)" + jsonNumber(data.value) + R"(,"points":)" + packed(data.points) + "}";
    }
};

[[noreturn]] void fail(const char* code, std::string text) { throw MessageError{code, std::move(text), {}}; }

// In the parameter's unit, before it is limited to the range.
double toParameterValue(const Parameter& spec, const MessageValue& value) {
    switch (spec.type) {
        case ParamType::float_:
        case ParamType::int_:
            if (const auto* number = std::get_if<double>(&value)) return *number;
            break;
        case ParamType::bool_:
            if (const auto* on = std::get_if<bool>(&value)) return *on ? 1 : 0;
            break;
        case ParamType::choice:
            if (const auto* option = std::get_if<std::string>(&value)) {
                const auto found = std::find(spec.options.begin(), spec.options.end(), *option);
                if (found != spec.options.end()) return static_cast<double>(found - spec.options.begin());
            }
            break;
    }
    fail("E_UNKNOWN_PARAM", "The value does not fit parameter '" + spec.id + "'");
}

// The arguments of a call.
class Arguments {
public:
    Arguments(const choc::value::Value& newArgs, std::initializer_list<std::string_view> names) : args(newArgs) {
        for (uint32_t i = 0; i < args.size(); ++i) {
            const std::string_view name = args.getObjectMemberAt(i).name;
            if (std::find(names.begin(), names.end(), name) == names.end())
                fail("E_BAD_ARGS", "Unknown argument '" + std::string(name) + "'");
        }
    }

    MessageValue value(const char* name) const {
        auto found = args.hasObjectMember(name) ? toMessageValue(args[name]) : std::nullopt;
        if (!found) fail("E_BAD_ARGS", std::string("Argument '") + name + "' is missing or has the wrong type");
        return std::move(*found);
    }

    std::string text(const char* name) const {
        const auto found = value(name);
        if (const auto* string = std::get_if<std::string>(&found)) return *string;
        fail("E_BAD_ARGS", std::string("Argument '") + name + "' has to be a string");
    }

    // In whole pixels.
    uint32_t length(const char* name) const {
        const auto found = value(name);
        if (const auto* number = std::get_if<double>(&found); number && *number > 0)
            return static_cast<uint32_t>(std::clamp(std::round(*number), 1.0, 65535.0));
        fail("E_BAD_ARGS", std::string("Argument '") + name + "' has to be a number above 0");
    }

private:
    const choc::value::Value& args;
};

}  // namespace

Bridge::Bridge(Engine& newEngine, Session& newSession, Presets& newPresets, HostInfo newHost, BridgeCallbacks newCallbacks)
    : engine(newEngine), session(newSession), presets(newPresets), host(std::move(newHost)), callbacks(std::move(newCallbacks)),
      parameters(newEngine.graph().parameters.size()), sentResources(newEngine.graph().resources.size()) {}

Bridge::~Bridge() { disconnect(); }

void Bridge::disconnect() {
    endEdits();
    clearSubscriptions();
    dialog.reset();
    connected = false;
    ++connection;
}

// ---- From the screen

template <typename Work>
void Bridge::reportErrors(const std::optional<int32_t>& req, Work&& work) {
    try {
        work();
    } catch (MessageError& error) {
        error.req = req;
        sendError(error);
    } catch (const std::exception& error) {
        sendError({"E_INTERNAL", error.what(), req});
    }
}

void Bridge::receive(std::string_view text) {
    std::optional<int32_t> req;
    reportErrors(req, [&] {
        const auto parsed = parseMessage(text);
        const auto* error = std::get_if<MessageError>(&parsed);
        const auto* good = std::get_if<Message>(&parsed);
        // A page that has not said hello gets no answers, unless it tries to and fails.
        if (!connected && !(good && std::holds_alternative<ReadyMessage>(*good)) && !(error && error->code == "E_PROTOCOL"))
            return;
        if (error) {
            if (error->code == "E_PROTOCOL") disconnect();
            return sendError(*error);
        }
        if (const auto* request = std::get_if<CallMessage>(good)) req = request->req;
        std::visit([this](const auto& content) { handle(content); }, *good);
    });
}

void Bridge::handle(const ReadyMessage&) {
    disconnect();
    connected = visible = true;
    lastFrame = lastAnswered = 0;
    sinceFrame = 0;
    sendHello();
}

size_t Bridge::findParameter(const std::string& id) const {
    const auto* found = engine.graph().findParameter(id);
    if (!found) fail("E_UNKNOWN_PARAM", "There is no parameter '" + id + "'");
    return static_cast<size_t>(found - engine.graph().parameters.data());
}

void Bridge::beginEdit(size_t index) {
    if (engine.graph().parameters[index].automatable) callbacks.beginEdit(index);
}

void Bridge::endEdit(size_t index) {
    if (engine.graph().parameters[index].automatable) callbacks.endEdit(index);
}

void Bridge::endEdits() {
    for (size_t i = 0; i < parameters.size(); ++i)
        if (std::exchange(parameters[i].editing, false)) endEdit(i);
}

void Bridge::handle(const ParamBeginMessage& content) {
    const auto index = findParameter(content.id);
    if (!std::exchange(parameters[index].editing, true)) beginEdit(index);
}

void Bridge::handle(const ParamSetMessage& content) {
    const auto index = findParameter(content.id);
    const auto& spec = engine.graph().parameters[index];
    const double value = constrainValue(spec, toParameterValue(spec, content.value));
    auto& status = parameters[index];
    if (!status.editing) beginEdit(index);
    engine.parameters().set(index, value);
    callbacks.changeValue(index, value);
    if (status.editing) {
        status.confirmed = value;
    } else {
        endEdit(index);
        status.due = true;
    }
}

void Bridge::handle(const ParamEndMessage& content) {
    const auto index = findParameter(content.id);
    auto& status = parameters[index];
    if (!std::exchange(status.editing, false)) return;
    status.confirmed.reset();
    status.due = true;
    endEdit(index);
}

void Bridge::handle(const CallMessage& content) {
    if (content.method == "resource.choose") return chooseResource(content);
    if (content.method.starts_with("preset.")) return callPreset(content);
    sendResult(content.req, call(content));
}

void Bridge::sendResult(int32_t req, const std::string& value) {
    callbacks.send(message("result", R"("req":)" + std::to_string(req) + R"(,"value":)" + value));
}

void Bridge::chooseResource(const CallMessage& content) {
    const Arguments args(content.args, {"id"});
    const auto id = args.text("id");
    if (!session.isChoosable(id)) fail("E_UNKNOWN_RESOURCE", "There is no resource '" + id + "' that can be chosen");
    if (dialog) fail("E_BUSY", "A file dialog is open already");
    dialog = callbacks.chooseFile([this, id, req = content.req](const std::optional<std::filesystem::path>& file) {
        const auto closing = std::move(dialog);  // Until the end, as it may own this function.
        reportErrors(req, [&] { sendResult(req, file ? useFile(id, *file) : "null"); });
    });
    if (!dialog) fail("E_INTERNAL", "There is no file dialog here");
}

void Bridge::callPreset(const CallMessage& content) {
    const auto answerWith = [&](auto toValue) -> Presets::Done {
        return [this, toValue, req = content.req, asked = connection](const PresetAnswer& answer) {
            if (asked != connection) return;
            reportErrors(req, [&] {
                if (answer.error) throw MessageError(*answer.error);
                sendResult(req, toValue(answer));
            });
        };
    };
    if (content.method == "preset.list") {
        const Arguments args(content.args, {});
        presets.list(answerWith([](const PresetAnswer& answer) {
            std::string list;
            for (const auto& preset : answer.presets) append(list, presetJson(preset));
            return "[" + list + "]";
        }));
    } else if (content.method == "preset.load") {
        const Arguments args(content.args, {"id"});
        presets.load(args.text("id"), answerWith([this](const PresetAnswer& answer) {
            loadPreset(answer.state);
            return std::string("null");
        }));
    } else if (content.method == "preset.save") {
        const Arguments args(content.args, {"name"});
        const auto name = args.text("name");
        auto state = session.savePreset();
        if (!state) fail("E_INTERNAL", "The state is too long to save");
        presets.save(name, std::move(*state), answerWith([](const PresetAnswer& answer) {
            return presetJson(answer.presets.front());
        }));
    } else if (content.method == "preset.delete") {
        const Arguments args(content.args, {"id"});
        presets.remove(args.text("id"), answerWith([](const PresetAnswer&) { return std::string("null"); }));
    } else {
        sendResult(content.req, call(content));
    }
}

// The screen gets the new values before the result, so that they are there when the call ends.
void Bridge::loadPreset(const std::vector<std::byte>& state) {
    std::string problem;
    if (!session.loadPreset(state, problem)) fail("E_IO", "The preset cannot be used. " + problem);
    callbacks.presetLoaded();
    sendHello();
}

std::string Bridge::useFile(const std::string& resource, const std::filesystem::path& file) {
    std::error_code error;
    const bool isFile = std::filesystem::is_regular_file(file, error);
    const auto size = isFile ? std::filesystem::file_size(file, error) : 0;
    if (!isFile || error || !std::ifstream(file, std::ios::binary)) fail("E_IO", "The file cannot be read");

    const auto index = static_cast<size_t>(engine.graph().findResource(resource) - engine.graph().resources.data());
    // An AUv3 may not open the file again later, so the state has to have room for its content.
    if (host.format == "auv3") {
        uint64_t total = size;
        for (size_t i = 0; i < sentResources.size(); ++i)
            if (const auto& other = session.resource(i); i != index && other.file) total += other.file->bytes.size();
        if (size > maxEmbeddedFile || total > maxEmbeddedTotal)
            fail("E_RESOURCE_TOO_LARGE", "The file is too large to be saved with the plugin's state");
    }
    session.chooseFile(resource, file);
    return resourceJson(index);
}

std::string Bridge::call(const CallMessage& content) {
    if (content.method == "param.format") {
        const Arguments args(content.args, {"id", "value"});
        const auto value = args.value("value");
        const auto& spec = engine.graph().parameters[findParameter(args.text("id"))];
        return jsonString(valueToText(spec, constrainValue(spec, toParameterValue(spec, value))));
    }
    if (content.method == "param.parse") {
        const Arguments args(content.args, {"id", "text"});
        const auto text = args.text("text");
        const auto& spec = engine.graph().parameters[findParameter(args.text("id"))];
        const auto value = textToValue(spec, text);
        if (!value) fail("E_BAD_ARGS", "'" + text + "' is not a value of parameter '" + spec.id + "'");
        return valueToJson(spec, constrainValue(spec, *value));
    }
    if (content.method == "resource.reset") {
        const Arguments args(content.args, {"id"});
        const auto id = args.text("id");
        if (!session.resetResource(id)) fail("E_UNKNOWN_RESOURCE", "There is no resource '" + id + "' that can be chosen");
        callbacks.stateChanged();
        return resourceJson(static_cast<size_t>(engine.graph().findResource(id) - engine.graph().resources.data()));
    }
    if (content.method == "ui.resize") {
        const Arguments args(content.args, {"width", "height"});
        const auto size = callbacks.resize({args.length("width"), args.length("height")});
        if (!size) fail("E_HOST_REFUSED", "The host does not change the size of the window");
        return R"({"width":)" + std::to_string(size->width) + R"(,"height":)" + std::to_string(size->height) + "}";
    }
    fail("E_UNKNOWN_METHOD", "Unknown method '" + content.method + "'");
}

void Bridge::handle(const SubscribeMessage& content) {
    const std::string_view topic = content.topic;
    if (topic == transportTopic) {
        wantsTransport = true;
        return;
    }
    if (topic == positionTopic) {
        wantsPosition = true;
        return;
    }
    if (topic == midiTopic) {
        if (!std::exchange(wantsMidi, true)) callbacks.takeMidi();  // Not what came before.
        return;
    }
    const auto id = topic.starts_with(streamTopic) ? topic.substr(streamTopic.size()) : std::string_view();
    const auto& known = engine.graph().streams;
    if (std::none_of(known.begin(), known.end(), [&](const Stream& stream) { return stream.id == id; }))
        fail("E_UNKNOWN_STREAM", "There is no topic '" + content.topic + "'");
    if (streams.emplace(id).second && visible) engine.setSubscribed(id, true);
}

void Bridge::handle(const UnsubscribeMessage& content) {
    const std::string_view topic = content.topic;
    if (topic == transportTopic) {
        wantsTransport = false;
        sentTransport.reset();
    }
    if (topic == positionTopic) wantsPosition = false;
    if (topic == midiTopic) wantsMidi = false;
    if (!topic.starts_with(streamTopic)) return;
    const auto found = streams.find(topic.substr(streamTopic.size()));
    if (found == streams.end()) return;
    engine.setSubscribed(*found, false);
    streams.erase(found);
}

void Bridge::clearSubscriptions() {
    for (const auto& id : streams) engine.setSubscribed(id, false);
    streams.clear();
    wantsTransport = wantsPosition = wantsMidi = false;
    sentTransport.reset();
}

void Bridge::handle(const FrameAckMessage& content) {
    if (content.seq <= lastFrame) lastAnswered = std::max(lastAnswered, content.seq);
}

void Bridge::handle(const UiSetMessage& content) {
    if (session.setUi(content.data)) callbacks.stateChanged();
}

// The blocks do not work for a screen that nobody sees.
void Bridge::handle(const UiVisibleMessage& content) {
    if (std::exchange(visible, content.visible) == content.visible) return;
    for (const auto& id : streams) engine.setSubscribed(id, visible);
}

void Bridge::handle(const MidiSendMessage& content) {
    if (!content.events.empty() && !callbacks.sendMidi(content.events))
        fail("E_TOO_LARGE", "There are too many MIDI events waiting for the engine");
}

// ---- To the screen

void Bridge::update(double seconds) {
    if (!connected) return;
    sendParameters();
    sendResources();
    sendTransport();
    sendMidi();
    sinceFrame += seconds;
    sendFrame();
}

void Bridge::setAudio(const AudioInfo& info) {
    const auto before = std::exchange(audio, info);
    if (!connected) return;
    if (!before || before->sampleRate != info.sampleRate || before->maxBlockSize != info.maxBlockSize) sendHello();
    else if (before->latency != info.latency) sendEvent("latency", R"({"samples":)" + std::to_string(info.latency) + "}");
}

void Bridge::stateRestored(const std::optional<std::string>& problem) {
    if (!connected) return;
    sendHello();
    if (problem) sendEvent("state.restoreFailed", R"({"message":)" + jsonString(*problem) + "}");
}

void Bridge::sendHello() {
    const auto& graph = engine.graph();
    std::string parameterList, streamList, resourceList;
    for (size_t i = 0; i < parameters.size(); ++i) append(parameterList, parameterJson(i));
    for (const auto& stream : graph.streams)
        append(streamList, R"({"id":)" + jsonString(stream.id) + R"(,"kind":)" + nameOf(streamKindNames, stream.kind) +
                               (stream.kind == StreamKind::spectrum ? R"(,"size":)" + std::to_string(stream.size) : "") + "}");
    for (size_t i = 0; i < sentResources.size(); ++i) {
        sentResources[i] = resourceJson(i);
        append(resourceList, sentResources[i]);
    }
    const auto& plugin = graph.plugin;
    std::string fields = R"("protocol":)" + jsonString(protocolVersion) + R"(,"engine":)" + jsonString(REACT2AP_VERSION);
    fields += R"(,"plugin":{"id":)" + jsonString(plugin.id) + R"(,"name":)" + jsonString(plugin.name) + R"(,"version":)" +
              jsonString(plugin.version) + R"(,"kind":)" + nameOf(pluginKindNames, plugin.kind) + "}";
    fields += R"(,"host":{"name":)" + textOrNull(host.name.value_or("")) + R"(,"version":)" +
              textOrNull(host.version.value_or("")) + R"(,"format":)" + jsonString(host.format) + R"(,"os":)" +
              jsonString(osName) + R"(,"offline":)" + (host.offline ? "true" : "false") + "}";
    fields += R"(,"audio":)";
    if (audio)
        fields += R"({"sampleRate":)" + jsonNumber(audio->sampleRate) + R"(,"maxBlockSize":)" +
                  std::to_string(audio->maxBlockSize) + R"(,"latency":)" + std::to_string(audio->latency) + "}";
    else
        fields += "null";
    fields += R"(,"frameRate":)" + std::to_string(frameRate);
    fields += R"(,"parameters":[)" + parameterList + R"(],"streams":[)" + streamList + R"(],"resources":[)" + resourceList + "]";
    fields += R"(,"ui":)" + (session.ui().empty() ? "{}" : session.ui());

    for (size_t i = 0; i < parameters.size(); ++i) {
        parameters[i].sent = engine.parameters().get(i);
        parameters[i].due = false;
        parameters[i].confirmed.reset();
    }
    callbacks.send(message("hello", fields));
}

std::string Bridge::parameterJson(size_t index) const {
    const auto& spec = engine.graph().parameters[index];
    const double value = engine.parameters().get(index);
    std::string json = R"({"id":)" + jsonString(spec.id) + R"(,"type":)" + nameOf(typeNames, spec.type) + R"(,"name":)" +
                       jsonString(spec.name) + R"(,"group":)" + textOrNull(spec.group);
    if (spec.type == ParamType::float_ || spec.type == ParamType::int_)
        json += R"(,"unit":)" + textOrNull(spec.unit) + R"(,"min":)" + jsonNumber(spec.min) + R"(,"max":)" + jsonNumber(spec.max);
    if (spec.type == ParamType::float_) {
        json += R"(,"scale":{"kind":)" + nameOf(scaleNames, spec.scale.kind);
        if (spec.scale.kind == ScaleKind::skew) json += R"(,"center":)" + jsonNumber(spec.scale.center);
        json += R"(},"step":)" + (spec.step > 0 ? jsonNumber(spec.step) : "null");
    }
    if (spec.type == ParamType::choice) {
        std::string options;
        for (const auto& option : spec.options) append(options, jsonString(option));
        json += R"(,"options":[)" + options + "]";
    }
    return json + R"(,"default":)" + valueToJson(spec, spec.defaultValue) + R"(,"automatable":)" +
           (spec.automatable ? "true" : "false") + R"(,"value":)" + valueToJson(spec, value) + R"(,"text":)" +
           jsonString(valueToText(spec, value)) + "}";
}

// Only the file's name, because the screen must not learn paths.
std::string Bridge::resourceJson(size_t index) const {
    const auto& spec = engine.graph().resources[index];
    const auto& state = session.resource(index);
    std::string name = state.name;
    if (state.source == ResourceSource::default_ && spec.defaultPath)
        name = spec.defaultPath->substr(spec.defaultPath->find_last_of('/') + 1);
    const auto status = session.status(index);
    return R"({"id":)" + jsonString(spec.id) + R"(,"kind":)" + nameOf(resourceKindNames, spec.kind) + R"(,"status":)" +
           nameOf(statusNames, status) + R"(,"name":)" + textOrNull(name) + R"(,"embedded":)" +
           (state.source == ResourceSource::embedded ? "true" : "false") +
           (status == ResourceStatus::failed ? R"(,"message":)" + jsonString(session.problem(index)) : "") + "}";
}

void Bridge::sendParameters() {
    std::string values;
    for (size_t i = 0; i < parameters.size(); ++i) {
        auto& status = parameters[i];
        // The host may move a parameter the user holds, but the knob must not jump.
        if (status.editing && !status.confirmed) continue;
        const double value = status.editing ? *status.confirmed : engine.parameters().get(i);
        if (!status.editing && !status.due && value == status.sent) continue;
        status.sent = value;
        status.due = false;
        status.confirmed.reset();
        const auto& spec = engine.graph().parameters[i];
        append(values, jsonString(spec.id) + ":[" + valueToJson(spec, value) + "," + jsonString(valueToText(spec, value)) + "]");
    }
    if (!values.empty()) callbacks.send(message("params", R"("values":{)" + values + "}"));
}

void Bridge::sendResources() {
    for (size_t i = 0; i < sentResources.size(); ++i) {
        auto now = resourceJson(i);
        if (now == sentResources[i]) continue;
        sentResources[i] = std::move(now);
        sendEvent("resource", sentResources[i]);
    }
}

void Bridge::sendTransport() {
    if (!wantsTransport) return;
    const auto now = callbacks.transport();
    if (sentTransport && isSameState(*sentTransport, now)) return;
    sentTransport = now;
    sendEvent("transport", transportJson(now));
}

// A screen that comes back gets the newest events it missed, so that no key stays down.
void Bridge::sendMidi() {
    if (!wantsMidi || !visible) return;
    std::string events;
    for (const auto& event : callbacks.takeMidi()) {
        std::string item = "[" + jsonNumber(event.seconds);
        for (const int byte : event.bytes) item += "," + std::to_string(byte);
        append(events, item + "]");
    }
    if (!events.empty()) sendEvent("midi", R"({"events":[)" + events + "]}");
}

void Bridge::sendFrame() {
    if (!visible || (streams.empty() && !wantsPosition) || lastFrame - lastAnswered >= maxUnansweredFrames) return;
    std::string data;
    engine.readStreams(std::exchange(sinceFrame, 0), [&](const Stream& stream, const StreamData& content) {
        append(data, jsonString(stream.id) + ":" + std::visit(StreamWriter(), content));
    });
    if (wantsPosition) append(data, jsonString(transportTopic) + ":{" + positionJson(callbacks.transport()) + "}");
    if (data.empty()) return;
    callbacks.send(message("frame", R"("seq":)" + std::to_string(++lastFrame) + R"(,"data":{)" + data + "}"));
}

void Bridge::sendEvent(std::string_view name, const std::string& data) {
    callbacks.send(message("event", R"("name":)" + jsonString(name) + R"(,"data":)" + data));
}

void Bridge::sendError(const MessageError& error) {
    callbacks.send(message("error", (error.req ? R"("req":)" + std::to_string(*error.req) + "," : "") + R"("code":)" +
                                        jsonString(error.code) + R"(,"message":)" + jsonString(error.message)));
}

}  // namespace react2ap
