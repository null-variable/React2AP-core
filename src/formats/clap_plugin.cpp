#include "formats/clap_plugin.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <exception>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "bridge/bridge.h"
#include "bridge/presets.h"
#include "clapwrapper/wrapper_host.h"
#include "engine/engine.h"
#include "engine/parameter_text.h"
#include "engine/session.h"
#include "formats/edit_queue.h"
#include "formats/midi_queue.h"
#include "platform/handoff.h"
#include "platform/realtime.h"
#if defined(__APPLE__) || defined(_WIN32) || defined(__linux__)
#define REACT2AP_HAS_WINDOW 1
#include "platform/file_dialog.h"
#include "platform/web_screen.h"
#endif

namespace react2ap {
namespace {

constexpr size_t eventCapacity = 1024;
constexpr size_t shownMidiEvents = 256;  // The most the screen gets at once.

// Cuts long text between characters, not inside one.
void copyText(char* out, size_t size, std::string_view text) {
    if (size == 0) return;
    size_t length = std::min(text.size(), size - 1);
    if (length < text.size())
        while (length > 0 && (static_cast<unsigned char>(text[length]) & 0xC0) == 0x80) --length;
    std::copy_n(text.data(), length, out);
    out[length] = '\0';
}

// Hosts turn values into 0 to 1 without knowing about scales, so floats are handed over that way.
double toHost(const Parameter& p, double value) { return p.type == ParamType::float_ ? toNormalized(p, value) : value; }
double fromHost(const Parameter& p, double value) {
    return p.type == ParamType::float_ && std::isfinite(value) ? fromNormalized(p, value) : value;
}

struct AudioPort {
    const Bus* bus;
    size_t index;  // Among the audio buses of its direction, as the engine counts them.
};

class ClapPlugin {
public:
    ClapPlugin(const PluginBundle& newBundle, const clap_host_t* newHost) : bundle(newBundle), host(newHost) {
        plugin.desc = &bundle.descriptor;
        plugin.plugin_data = this;
        plugin.init = [](const clap_plugin_t* p) { return guarded([&] { return self(p).init(); }); };
        plugin.destroy = [](const clap_plugin_t* p) { delete &self(p); };
        plugin.activate = [](const clap_plugin_t* p, double rate, uint32_t, uint32_t maxFrames) {
            return guarded([&] { return self(p).activate(rate, maxFrames); });
        };
        plugin.deactivate = [](const clap_plugin_t* p) {
            self(p).active = false;
            if (self(p).engine) self(p).engine->deactivate();
        };
        plugin.start_processing = [](const clap_plugin_t*) { return true; };
        plugin.stop_processing = [](const clap_plugin_t*) {};
        plugin.reset = [](const clap_plugin_t* p) {
            if (!self(p).engine) return;
            self(p).engine->reset();
            self(p).midi.clear();
            self(p).screenMidi.clear();
        };
        plugin.process = [](const clap_plugin_t* p, const clap_process_t* data) { return self(p).process(*data); };
        plugin.get_extension = [](const clap_plugin_t* p, const char* id) { return self(p).extension(id); };
        plugin.on_main_thread = [](const clap_plugin_t* p) {
            guarded([&] {
                if (self(p).session) {
                    self(p).session->update();
                    if (self(p).session->takeChange()) self(p).markDirty();
                    self(p).presets->update();
                }
                self(p).offerEdits();
                return true;
            });
        };
    }

    ~ClapPlugin() {
        hostParams = nullptr;  // The bridge ends open edits, but the host must not be called any more.
#if defined(REACT2AP_HAS_WINDOW)
        destroyWindow(&plugin);
#endif
    }

    const clap_plugin_t* interface() const { return &plugin; }

private:
    static ClapPlugin& self(const clap_plugin_t* p) { return *static_cast<ClapPlugin*>(p->plugin_data); }

    // Exceptions, such as running out of memory, must not reach the host.
    template <typename Work>
    static bool guarded(Work&& work) {
        try {
            return work();
        } catch (const std::exception&) {
            return false;
        }
    }

    template <typename Extension>
    const Extension* hostExtension(const char* id) const {
        return static_cast<const Extension*>(host->get_extension(host, id));
    }

    // ---- Lifecycle

    bool init() {
        hostParams = hostExtension<clap_host_params_t>(CLAP_EXT_PARAMS);
        hostLatency = hostExtension<clap_host_latency_t>(CLAP_EXT_LATENCY);
        hostTail = hostExtension<clap_host_tail_t>(CLAP_EXT_TAIL);
        hostState = hostExtension<clap_host_state_t>(CLAP_EXT_STATE);

        auto problem = bundle.problem;
        if (bundle.graph) {
            std::vector<GraphError> errors;
            engine = Engine::create(*bundle.graph, errors);
            if (!engine) problem = errors.front().path + ": " + errors.front().message;
        }
        if (!engine) {
            if (const auto* log = hostExtension<clap_host_log_t>(CLAP_EXT_LOG))
                log->log(host, CLAP_LOG_ERROR, ("graph.json cannot be used, the plugin stays silent. " + problem).c_str());
            return true;
        }

        const auto& graph = engine->graph();
        for (size_t i = 0; i < graph.parameters.size(); ++i) parameterByHostId.emplace(graph.parameters[i].hostId, i);
        for (const auto& bus : graph.buses) {
            if (bus.kind == PortKind::midi) {
                (bus.isInput ? midiInputs : midiOutputs).push_back(&bus);
                continue;
            }
            auto& ports = bus.isInput ? inputPorts : outputPorts;
            ports.push_back({&bus, ports.size()});
        }
        // CLAP wants the main port first.
        for (auto* ports : {&inputPorts, &outputPorts})
            std::stable_partition(ports->begin(), ports->end(), [](const AudioPort& port) { return port.bus->main; });
        inputs.resize(inputPorts.size());
        outputs.resize(outputPorts.size());
        inputsNow.resize(inputPorts.size());
        outputsNow.resize(outputPorts.size());
        events.reserve(eventCapacity);
        midi.reserve(maxMidiEvents);
        midiOutput.reserve(engine->midiOutputCapacity());
        playedMidi.prepare(shownMidiEvents, maxMidiEvents);
        session.emplace(*engine, bundle.resources, [this] { host->request_callback(host); });
        presets.emplace(bundle.resources / "presets", userPresetFolder(graph.plugin), [this] { host->request_callback(host); });
        connectBridge();
        return true;
    }

    HostInfo hostInfo() const {
        const auto text = [](const char* s) { return s && *s ? std::optional<std::string>(s) : std::nullopt; };
        const auto* wrapper = hostExtension<clap_wrapper_host_information_t>(CLAP_WRAPPER_HOST_INFORMATION);
        if (!wrapper) return {text(host->name), text(host->version), "clap", offline};
        // The version is the wrapper's own, so the real host's stays unknown.
        const std::string flavor = wrapper->get_wrapper_flavor(host);
        return {text(wrapper->get_underlying_host_name(host)), std::nullopt,
                flavor == CLAP_WRAPPER_HOST_FLAVOR_AUV2 ? "au" : flavor, offline};
    }

    void connectBridge() {
        const auto push = [this](Edit::Kind kind, size_t i, double value) {
            edits.push({kind, i, value});
            offerEdits();
        };
        bridge.emplace(*engine, *session, *presets, hostInfo(),
                       BridgeCallbacks{[this](const std::string& text) {
                                           if (sendToScreen) sendToScreen(screen, text.data(), text.size());
                                       },
                                       [push](size_t i) { push(Edit::Kind::begin, i, 0); },
                                       [this, push](size_t i, double value) {
                                           const auto& spec = engine->graph().parameters[i];
                                           push(Edit::Kind::value, i, toHost(spec, value));
                                           // Has no gesture, from which some hosts learn of a change.
                                           if (!spec.automatable) markDirty();
                                           restartIfNeeded();
                                       },
                                       [push](size_t i) { push(Edit::Kind::end, i, 0); }, [this] { markDirty(); },
                                       [this](ScreenSize wanted) { return requestSize(wanted); },
                                       [this](FileDialog::Done done) { return openDialog(std::move(done)); },
                                       [this] {
                                           stateReplaced();
                                           markDirty();
                                       },
                                       [this] { return transport.read(); },
                                       [this](const std::vector<TimedMidi>& sent) { return playFromScreen(sent); },
                                       [this] { return takePlayedMidi(); }});
    }

    // Without a MIDI input or without audio nothing could play the events, now or later.
    bool playFromScreen(const std::vector<TimedMidi>& sent) {
        if (midiInputs.empty() || !active) return true;
        if (!screenMidi.push(sent)) return false;
        host->request_process(host);
        return true;
    }

    std::vector<TimedMidi> takePlayedMidi() {
        std::vector<TimedMidi> result;
        uint64_t from = 0, to = 0;
        do {
            result.clear();
            to = playedMidi.written();
            from = std::max({shownMidi, playedMidi.oldest(), to - std::min<uint64_t>(to, shownMidiEvents)});
            uint64_t first = 0;
            for (uint64_t i = from; i < to; ++i) {
                const uint64_t packed = playedMidi.at(i);
                const uint64_t time = packed >> 24;
                if (i == from) first = time;
                // The time has 40 bits and may have wrapped around in between.
                const uint64_t distance = (time - first) & ((uint64_t{1} << 40) - 1);
                result.push_back({static_cast<double>(distance) / sampleRate,
                                  {static_cast<uint8_t>(packed >> 16), static_cast<uint8_t>(packed >> 8), static_cast<uint8_t>(packed)}});
            }
        } while (from < to && !playedMidi.stillHolds(from));
        shownMidi = to;
        return result;
    }

    std::unique_ptr<FileDialog> openDialog([[maybe_unused]] FileDialog::Done done) {
#if defined(REACT2AP_HAS_WINDOW)
        const std::vector<std::string> extensions{"wav", "aif", "aiff", "flac"};
        auto guardedDone = [done = std::move(done)](auto file) {
            guarded([&] {
                done(std::move(file));
                return true;
            });
        };
#if defined(__linux__)
        return web ? web->openFileDialog(extensions, std::move(guardedDone)) : nullptr;
#else
        return openFileDialog(extensions, std::move(guardedDone));
#endif
#else
        return nullptr;
#endif
    }

    std::optional<ScreenSize> requestSize([[maybe_unused]] ScreenSize wanted) {
#if defined(REACT2AP_HAS_WINDOW)
        if (!web) return {};
        const auto size = fitScreen(ui(), wanted);
        if (size == windowSize_) return size;
        const auto* hostGui = hostExtension<clap_host_gui_t>(CLAP_EXT_GUI);
        hostChoseSize = false;
        const auto inWindow = toWindow(size);
        if (!hostGui || !hostGui->request_resize(host, inWindow.width, inWindow.height) || !web) return {};
        // A host that agrees need not call set_size().
        if (!hostChoseSize) {
            windowSize_ = size;
            web->setSize(inWindow);
        }
        return windowSize_;
#else
        return {};
#endif
    }

    // After a state or a preset has been loaded.
    void stateReplaced() {
        if (offline) session->finishLoading();
        if (hostParams) hostParams->rescan(host, CLAP_PARAM_RESCAN_VALUES);
        restartIfNeeded();
    }

    void markDirty() {
        if (hostState) hostState->mark_dirty(host);
    }

    // Main thread. Has the host fetch the edits, in process() or flush().
    void offerEdits() {
        edits.moveWaiting();
        if (hostParams && !edits.isEmpty()) hostParams->request_flush(host);
    }

    // Where the host takes events: the audio thread while active, otherwise the main thread.
    void sendEdits(const clap_output_events_t* out) {
        if (!out) return;
        const bool done = edits.drain([&](const Edit& edit) {
            const auto id = engine->graph().parameters[edit.parameter].hostId;
            if (edit.kind == Edit::Kind::value) {
                clap_event_param_value_t event{};
                event.header = {sizeof event, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
                event.param_id = id;
                event.note_id = event.port_index = event.channel = event.key = -1;
                event.value = edit.value;
                return out->try_push(out, &event.header);
            }
            const auto type = edit.kind == Edit::Kind::begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END;
            clap_event_param_gesture_t event{};
            event.header = {sizeof event, 0, CLAP_CORE_EVENT_SPACE_ID, static_cast<uint16_t>(type), 0};
            event.param_id = id;
            return out->try_push(out, &event.header);
        });
        // The rest has to be offered again, which only the main thread may do.
        if (!done || edits.isOverflowing()) host->request_callback(host);
    }

    bool activate(double rate, uint32_t maxFrames) {
        if (!engine) return true;
        sampleRate = rate;
        if (offline) session->finishLoading();
        restartRequested = false;
        engine->activate(rate, static_cast<int>(std::min<uint32_t>(maxFrames, INT32_MAX)));
        const int latency = engine->latencySamples();
        if (std::exchange(reportedLatency, latency) != latency && hostLatency) hostLatency->changed(host);
        reportedTail = engine->tailSamples();
        midi.clear();
        screenMidi.clear();
        active = true;
        bridge->setAudio({rate, static_cast<int>(std::min<uint32_t>(maxFrames, INT32_MAX)), latency});
        return true;
    }

    // Any thread. An inactive plugin takes the new latency when it is activated.
    void restartIfNeeded() {
        if (active && engine->parameters().needsRestart() && !restartRequested.exchange(true)) host->request_restart(host);
    }

    // ---- Audio

    clap_process_status process(const clap_process_t& data) REACT2AP_REALTIME {
        if (!engine) {
            silence(data);
            return CLAP_PROCESS_SLEEP;
        }
        connect(data);
        sendEdits(data.out_events);  // First, because the host wants all events in the order of time.
        if (data.transport) readTransport(*data.transport);
        else tempo = 120, beat.reset(), transportNow = {};

        // Runs up to an event only when the tempo changes there or there are too many events at once.
        const int frames = static_cast<int>(data.frames_count);
        int start = 0;
        events.clear();
        screenMidi.take(frames, sampleRate, [&](int time, const auto& bytes) { insertInOrder(midi, {time, bytes}); });
        const uint32_t count = data.in_events ? data.in_events->size(data.in_events) : 0;
        for (uint32_t i = 0; i < count; ++i) {
            const auto* header = data.in_events->get(data.in_events, i);
            const int time = std::clamp(static_cast<int>(std::min<uint32_t>(header->time, INT32_MAX)), start, frames);
            if (header->space_id != CLAP_CORE_EVENT_SPACE_ID) continue;
            if (header->type == CLAP_EVENT_TRANSPORT) {
                run(start, time, data.out_events);
                start = time;
                readTransport(*reinterpret_cast<const clap_event_transport_t*>(header));
            } else if (const auto change = readParameter(*header)) {
                if (events.size() == eventCapacity) {
                    run(start, time, data.out_events);
                    start = time;
                }
                events.push_back({time - start, change->first, change->second});
            } else if (auto event = readMidi(*header)) {
                if (midi.size() == maxMidiEvents) {
                    run(start, time, data.out_events);
                    start = time;
                }
                event->time = time - start;
                insertInOrder(midi, *event);
            }
        }
        const bool idle = run(start, frames, data.out_events) && midi.empty() && !screenMidi.isWaiting();
        transport.write(transportNow);

        restartIfNeeded();
        if (const auto tail = engine->tailSamples(); std::exchange(reportedTail, tail) != tail && hostTail)
            hostTail->changed(host);
        return idle ? CLAP_PROCESS_SLEEP : CLAP_PROCESS_CONTINUE;
    }

    static void silence(const clap_process_t& data) {
        for (uint32_t i = 0; i < data.audio_outputs_count; ++i)
            for (uint32_t c = 0; c < data.audio_outputs[i].channel_count; ++c)
                if (data.audio_outputs[i].data32) std::fill_n(data.audio_outputs[i].data32[c], data.frames_count, 0.0f);
    }

    void connect(const clap_process_t& data) {
        const auto isUsable = [](const AudioPort& port, const clap_audio_buffer_t& buffer) {
            return buffer.data32 && buffer.channel_count >= static_cast<uint32_t>(port.bus->channels);
        };
        for (size_t i = 0; i < inputPorts.size(); ++i) {
            auto& input = inputs[inputPorts[i].index] = {};
            if (i >= data.audio_inputs_count || !isUsable(inputPorts[i], data.audio_inputs[i])) continue;
            std::copy_n(data.audio_inputs[i].data32, inputPorts[i].bus->channels, input.channels.begin());
        }
        for (size_t i = 0; i < outputPorts.size(); ++i) {
            auto& output = outputs[outputPorts[i].index] = {};
            if (i >= data.audio_outputs_count || !isUsable(outputPorts[i], data.audio_outputs[i])) continue;
            data.audio_outputs[i].constant_mask = 0;
            std::copy_n(data.audio_outputs[i].data32, outputPorts[i].bus->channels, output.channels.begin());
        }
    }

    void readTransport(const clap_event_transport_t& event) {
        const auto has = [&](uint32_t flag) { return (event.flags & flag) != 0; };
        const auto toBeats = [](clap_beattime time) { return static_cast<double>(time) / static_cast<double>(CLAP_BEATTIME_FACTOR); };
        auto& now = transportNow = {};
        now.playing = has(CLAP_TRANSPORT_IS_PLAYING);
        now.recording = has(CLAP_TRANSPORT_IS_RECORDING);
        if (has(CLAP_TRANSPORT_HAS_TEMPO) && std::isfinite(event.tempo) && event.tempo > 0) now.tempo = event.tempo;
        if (has(CLAP_TRANSPORT_HAS_TIME_SIGNATURE) && event.tsig_num > 0 && event.tsig_denom > 0)
            now.timeSignature = {event.tsig_num, event.tsig_denom};
        // Some wrappers report a loop without knowing where it is.
        if (has(CLAP_TRANSPORT_IS_LOOP_ACTIVE) && event.loop_end_beats > event.loop_start_beats)
            now.loop = {toBeats(event.loop_start_beats), toBeats(event.loop_end_beats)};
        if (has(CLAP_TRANSPORT_HAS_BEATS_TIMELINE)) now.beats = toBeats(event.song_pos_beats);
        if (has(CLAP_TRANSPORT_HAS_SECONDS_TIMELINE))
            now.seconds = static_cast<double>(event.song_pos_seconds) / static_cast<double>(CLAP_SECTIME_FACTOR);
        tempo = now.tempo.value_or(120);
        beat = *now.playing ? now.beats : std::nullopt;
    }

    // The parameter's index and its value in its own unit.
    std::optional<std::pair<size_t, double>> readParameter(const clap_event_header_t& header) const {
        if (header.space_id != CLAP_CORE_EVENT_SPACE_ID || header.type != CLAP_EVENT_PARAM_VALUE) return {};
        const auto& event = reinterpret_cast<const clap_event_param_value_t&>(header);
        const auto found = parameterByHostId.find(event.param_id);
        if (found == parameterByHostId.end()) return {};
        return std::pair{found->second, fromHost(engine->graph().parameters[found->second], event.value)};
    }

    // Its time is still 0. Some wrappers send notes to a port that asks for MIDI.
    std::optional<MidiEvent> readMidi(const clap_event_header_t& header) const {
        MidiEvent result;
        int port = 0;
        if (header.type == CLAP_EVENT_MIDI) {
            const auto& event = reinterpret_cast<const clap_event_midi_t&>(header);
            port = event.port_index;
            std::copy_n(event.data, 3, result.bytes.begin());
        } else if (header.type == CLAP_EVENT_NOTE_ON || header.type == CLAP_EVENT_NOTE_OFF) {
            const auto& event = reinterpret_cast<const clap_event_note_t&>(header);
            if (event.key < 0 || event.key > 127 || event.channel < 0 || event.channel > 15) return {};
            port = event.port_index;
            const bool isOn = header.type == CLAP_EVENT_NOTE_ON;
            // A note on with velocity 0 would be a note off.
            const auto velocity = std::clamp(std::lround(event.velocity * 127), isOn ? 1L : 0L, 127L);
            result.bytes = {static_cast<uint8_t>((isOn ? 0x90 : 0x80) | event.channel), static_cast<uint8_t>(event.key),
                            static_cast<uint8_t>(velocity)};
        } else {
            return {};
        }
        result.bus = static_cast<size_t>(std::max(port, 0));  // -1 means any port.
        return result.bus < midiInputs.size() ? std::optional(result) : std::nullopt;
    }

    // Hands over the collected events. Those at `end` take effect after it.
    bool run(int start, int end, const clap_output_events_t* out) {
        for (size_t i = 0; i < inputs.size(); ++i)
            for (size_t c = 0; c < 2; ++c)
                inputsNow[i].channels[c] = inputs[i].channels[c] ? inputs[i].channels[c] + start : nullptr;
        for (size_t i = 0; i < outputs.size(); ++i)
            for (size_t c = 0; c < 2; ++c)
                outputsNow[i].channels[c] = outputs[i].channels[c] ? outputs[i].channels[c] + start : nullptr;
        const int frames = end - start;
        const auto later = std::find_if(midi.begin(), midi.end(), [&](const MidiEvent& event) { return event.time >= frames; });
        const auto count = static_cast<size_t>(later - midi.begin());
        playedMidi.write(count, [&](size_t i) {
            const auto& bytes = midi[i].bytes;
            return (clock + static_cast<uint64_t>(midi[i].time)) << 24 | uint64_t{bytes[0]} << 16 | uint64_t{bytes[1]} << 8 | bytes[2];
        });
        midiOutput.clear();
        const bool idle = engine->process(
            {inputsNow, outputsNow, events, frames, tempo, offline, beat, std::span(midi).first(count), &midiOutput});
        for (const auto& event : midiOutput) {
            clap_event_midi_t sent{};
            sent.header = {sizeof sent, static_cast<uint32_t>(start + event.time), CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
            sent.port_index = static_cast<uint16_t>(event.bus);
            std::copy(event.bytes.begin(), event.bytes.end(), sent.data);
            if (out) out->try_push(out, &sent.header);
        }
        if (beat) *beat += frames * tempo / 60 / sampleRate;
        clock += static_cast<uint64_t>(frames);
        events.clear();
        midi.erase(midi.begin(), later);
        for (auto& event : midi) event.time -= frames;
        return idle;
    }

    // ---- Extensions

    const void* extension(std::string_view id) const {
        static constexpr clap_plugin_params_t params{countParameters, parameterInfo, parameterValue,
                                                     parameterText,   parseParameter, flush};
        static constexpr clap_plugin_audio_ports_t audioPorts{countPorts, portInfo};
        static constexpr clap_plugin_note_ports_t notePorts{countNotePorts, notePortInfo};
        static constexpr clap_plugin_state_t state{save, load};
        static constexpr clap_plugin_latency_t latency{
            [](const clap_plugin_t* p) { return static_cast<uint32_t>(self(p).reportedLatency); }};
        // Infinite from INT32_MAX on.
        static constexpr clap_plugin_tail_t tail{[](const clap_plugin_t* p) {
            return self(p).engine ? static_cast<uint32_t>(std::min<int64_t>(self(p).engine->tailSamples(), INT32_MAX)) : 0;
        }};
        static constexpr ScreenExtension screenCalls{openScreen, receiveFromScreen, updateScreen, closeScreen};
        static constexpr clap_plugin_render_t render{[](const clap_plugin_t*) { return false; }, setRenderMode};
        if (id == CLAP_EXT_PARAMS) return &params;
        if (id == CLAP_EXT_AUDIO_PORTS) return &audioPorts;
        if (id == CLAP_EXT_NOTE_PORTS && !(midiInputs.empty() && midiOutputs.empty())) return &notePorts;
        if (id == CLAP_EXT_STATE) return &state;
        if (id == CLAP_EXT_LATENCY) return &latency;
        if (id == CLAP_EXT_TAIL) return &tail;
        if (id == CLAP_EXT_RENDER) return &render;
        if (id == screenExtension) return &screenCalls;
#if defined(REACT2AP_HAS_WINDOW)
        static constexpr clap_plugin_gui_t gui{
            isWindowSupported,
            [](const clap_plugin_t*, const char** api, bool* isFloating) {
                *api = windowApi;
                *isFloating = false;
                return true;
            },
            createWindow,
            destroyWindow,
            setScale,
            windowSize,
            [](const clap_plugin_t* p) { return self(p).ui().resizable; },
            resizeHints,
            adjustWindow,
            resizeWindow,
            [](const clap_plugin_t* p, const clap_window_t* parent) {
                return self(p).web && std::string_view(parent->api) == windowApi && self(p).web->setParent(parent->ptr);
            },
            [](const clap_plugin_t*, const clap_window_t*) { return false; },
            [](const clap_plugin_t*, const char*) {},
            [](const clap_plugin_t* p) { return showWindow(p, true); },
            [](const clap_plugin_t* p) { return showWindow(p, false); }};
        if (id == CLAP_EXT_GUI && engine && engine->graph().plugin.ui) return &gui;
#if defined(__linux__)
        static constexpr clap_plugin_timer_support_t timers{[](const clap_plugin_t* p, clap_id timer) {
            if (!self(p).frameTimer || timer != *self(p).frameTimer) return;
            self(p).receiveFromWeb();  // For hosts that do not watch the socket.
            if (self(p).web) self(p).web->frame();
        }};
        static constexpr clap_plugin_posix_fd_support_t descriptors{
            [](const clap_plugin_t* p, int, clap_posix_fd_flags_t) { self(p).receiveFromWeb(); }};
        if (id == CLAP_EXT_TIMER_SUPPORT) return &timers;
        if (id == CLAP_EXT_POSIX_FD_SUPPORT) return &descriptors;
#endif
#endif
        return nullptr;
    }

#if defined(REACT2AP_HAS_WINDOW)
    // Only for a plugin that has a screen, as the others do not offer the extension.
    const UiInfo& ui() const { return *engine->graph().plugin.ui; }

#if defined(_WIN32)
    static constexpr const char* windowApi = CLAP_WINDOW_API_WIN32;
#elif defined(__linux__)
    static constexpr const char* windowApi = CLAP_WINDOW_API_X11;
    static constexpr uint32_t frameMilliseconds = 16;

    // The host's event loop runs the screen. Without a timer there it would never move.
    bool watchWeb() {
        web->setScale(scale);
        const auto* timers = hostExtension<clap_host_timer_support_t>(CLAP_EXT_TIMER_SUPPORT);
        clap_id timer = CLAP_INVALID_ID;
        if (!timers || !timers->register_timer(host, frameMilliseconds, &timer)) return false;
        frameTimer = timer;
        const auto* descriptors = hostExtension<clap_host_posix_fd_support_t>(CLAP_EXT_POSIX_FD_SUPPORT);
        if (descriptors && descriptors->register_fd(host, web->descriptor(), CLAP_POSIX_FD_READ | CLAP_POSIX_FD_ERROR))
            watched = web->descriptor();
        return true;
    }

    void unwatchSocket() {
        if (watched) hostExtension<clap_host_posix_fd_support_t>(CLAP_EXT_POSIX_FD_SUPPORT)->unregister_fd(host, *watched);
        watched.reset();
    }

    void unwatchWeb() {
        unwatchSocket();
        if (frameTimer) hostExtension<clap_host_timer_support_t>(CLAP_EXT_TIMER_SUPPORT)->unregister_timer(host, *frameTimer);
        frameTimer.reset();
    }

    void receiveFromWeb() {
        // A closed socket can always be read, so the host would call without end.
        if (web && !web->receive()) unwatchSocket();
    }
#else
    static constexpr const char* windowApi = CLAP_WINDOW_API_COCOA;
#endif

    // Hosts count pixels of the window, the graph and the screen those of the page.
    ScreenSize toWindow(ScreenSize size) const {
        const auto scaled = [&](uint32_t length) { return static_cast<uint32_t>(std::lround(length * scale)); };
        return {scaled(size.width), scaled(size.height)};
    }
    ScreenSize toPage(ScreenSize size) const {
        const auto scaled = [&](uint32_t length) { return static_cast<uint32_t>(std::lround(length / scale)); };
        return {scaled(size.width), scaled(size.height)};
    }

    static bool setScale(const clap_plugin_t* p, double scale) {
#if defined(_WIN32) || defined(__linux__)
        auto& me = self(p);
        if (!(scale > 0)) return false;
        me.scale = scale;
#if defined(__linux__)
        if (me.web) me.web->setScale(scale);
#endif
        if (me.web) me.web->setSize(me.toWindow(me.windowSize_));
        return true;
#else
        (void)p, (void)scale;
        return false;  // The system scales.
#endif
    }

    static bool isWindowSupported(const clap_plugin_t*, const char* api, bool isFloating) {
        return !isFloating && api && std::string_view(api) == windowApi;
    }

    static bool createWindow(const clap_plugin_t* p, const char* api, bool isFloating) {
        auto& me = self(p);
        if (!isWindowSupported(p, api, isFloating) || me.web) return false;
        // Opens again at the size it had.
        if (me.windowSize_ == ScreenSize{}) me.windowSize_ = {static_cast<uint32_t>(me.ui().width), static_cast<uint32_t>(me.ui().height)};
        me.windowSize_ = fitScreen(me.ui(), me.windowSize_);
        return guarded([&] {
            me.web = WebScreen::create(me.bundle.resources / "ui", readDevServer(me.bundle.resources), me.toWindow(me.windowSize_),
                                       {[p](std::string_view text) { receiveFromScreen(p, text.data(), text.size()); },
                                        [p](double seconds) { updateScreen(p, seconds); }});
            if (me.web && openScreen(p, me.web.get(), [](void* context, const char* text, size_t size) {
                    static_cast<WebScreen*>(context)->send({text, size});
                })) {
#if defined(__linux__)
                if (me.watchWeb()) return true;
                closeScreen(p);
#else
                return true;
#endif
            }
            me.web.reset();
            return false;
        });
    }

    static void destroyWindow(const clap_plugin_t* p) {
        auto& me = self(p);
        if (!me.web) return;
#if defined(__linux__)
        me.unwatchWeb();
#endif
        closeScreen(p);
        me.web.reset();
    }

    static bool windowSize(const clap_plugin_t* p, uint32_t* width, uint32_t* height) {
        if (!self(p).web) return false;
        const auto size = self(p).toWindow(self(p).windowSize_);
        *width = size.width;
        *height = size.height;
        return true;
    }

    static bool resizeHints(const clap_plugin_t* p, clap_gui_resize_hints_t* hints) {
        const auto& info = self(p).ui();
        *hints = {info.resizable, info.resizable, info.aspectRatio.has_value(), 1, 1};
        if (info.aspectRatio) {
            constexpr double precision = 10000;
            const double width = (*info.aspectRatio)[0] / (*info.aspectRatio)[1] * precision;
            hints->aspect_ratio_width = static_cast<uint32_t>(std::clamp(std::round(width), 1.0, 4e9));
            hints->aspect_ratio_height = static_cast<uint32_t>(precision);
        }
        return true;
    }

    static bool adjustWindow(const clap_plugin_t* p, uint32_t* width, uint32_t* height) {
        const auto& me = self(p);
        const auto size = me.toWindow(fitScreen(me.ui(), me.toPage({*width, *height})));
        *width = size.width;
        *height = size.height;
        return true;
    }

    // Some hosts pass on sizes they did not have adjusted. The screen then takes the closest one.
    static bool resizeWindow(const clap_plugin_t* p, uint32_t width, uint32_t height) {
        auto& me = self(p);
        if (!me.web) return false;
        me.hostChoseSize = true;
        me.windowSize_ = fitScreen(me.ui(), me.toPage({width, height}));
        const auto size = me.toWindow(me.windowSize_);
        // With a scale, not every size of the window is a whole number of the page's pixels.
        const auto isClose = [&](uint32_t a, uint32_t b) { return a == b || (me.scale != 1 && std::max(a, b) - std::min(a, b) <= me.scale); };
        const bool fits = isClose(size.width, width) && isClose(size.height, height);
        me.web->setSize(fits ? ScreenSize{width, height} : size);
        return fits;
    }

    static bool showWindow(const clap_plugin_t* p, bool visible) {
        if (!self(p).web) return false;
        self(p).web->setVisible(visible);
        return true;
    }
#endif

    static bool openScreen(const clap_plugin_t* p, void* context, void(CLAP_ABI* send)(void*, const char*, size_t)) {
        auto& me = self(p);
        if (!me.bridge || !send) return false;
        closeScreen(p);
        me.screen = context;
        me.sendToScreen = send;
        return true;
    }

    static void receiveFromScreen(const clap_plugin_t* p, const char* text, size_t size) {
        auto& me = self(p);
        if (!me.sendToScreen) return;
        guarded([&] {
            me.bridge->receive({text, size});
            return true;
        });
    }

    static void updateScreen(const clap_plugin_t* p, double seconds) {
        auto& me = self(p);
        if (!me.sendToScreen) return;
        guarded([&] {
            me.bridge->update(seconds);
            return true;
        });
    }

    static void closeScreen(const clap_plugin_t* p) {
        auto& me = self(p);
        if (!me.sendToScreen) return;
        guarded([&] {
            me.bridge->disconnect();
            return true;
        });
        me.sendToScreen = nullptr;
        me.screen = nullptr;
    }

    static bool setRenderMode(const clap_plugin_t* p, clap_plugin_render_mode mode) {
        auto& me = self(p);
        me.offline = mode == CLAP_RENDER_OFFLINE;
        if (me.bridge) me.bridge->setOffline(me.offline);
        return guarded([&] {
            if (me.offline && me.session) me.session->finishLoading();
            return true;
        });
    }

    static uint32_t countParameters(const clap_plugin_t* p) {
        return self(p).engine ? static_cast<uint32_t>(self(p).engine->graph().parameters.size()) : 0;
    }

    static bool parameterInfo(const clap_plugin_t* p, uint32_t index, clap_param_info_t* info) {
        if (index >= countParameters(p)) return false;
        const auto& spec = self(p).engine->graph().parameters[index];
        const bool isFloat = spec.type == ParamType::float_;
        *info = {};
        info->id = spec.hostId;
        if (spec.automatable) info->flags |= CLAP_PARAM_IS_AUTOMATABLE;
        if (!isFloat) info->flags |= CLAP_PARAM_IS_STEPPED;
        if (spec.type == ParamType::choice) info->flags |= CLAP_PARAM_IS_ENUM;
        if (spec.isBypass) info->flags |= CLAP_PARAM_IS_BYPASS;
        copyText(info->name, sizeof info->name, spec.name);
        copyText(info->module, sizeof info->module, spec.group);
        info->min_value = isFloat ? 0 : spec.min;
        info->max_value = isFloat ? 1 : spec.max;
        info->default_value = toHost(spec, constrainValue(spec, spec.defaultValue));
        return true;
    }

    // Null when there is no such parameter.
    const Parameter* parameter(clap_id id) const {
        const auto found = parameterByHostId.find(id);
        return found == parameterByHostId.end() ? nullptr : &engine->graph().parameters[found->second];
    }

    static bool parameterValue(const clap_plugin_t* p, clap_id id, double* value) {
        const auto* spec = self(p).parameter(id);
        if (!spec) return false;
        *value = toHost(*spec, self(p).engine->parameters().get(self(p).parameterByHostId.at(id)));
        return true;
    }

    static bool parameterText(const clap_plugin_t* p, clap_id id, double value, char* out, uint32_t size) {
        const auto* spec = self(p).parameter(id);
        if (!spec || !std::isfinite(value)) return false;
        return guarded([&] {
            copyText(out, size, valueToText(*spec, fromHost(*spec, value)));
            return true;
        });
    }

    static bool parseParameter(const clap_plugin_t* p, clap_id id, const char* text, double* value) {
        const auto* spec = self(p).parameter(id);
        if (!spec) return false;
        return guarded([&] {
            const auto parsed = textToValue(*spec, text);
            if (parsed) *value = toHost(*spec, *parsed);
            return parsed.has_value();
        });
    }

    // On the audio thread while active, otherwise on the main thread.
    static void flush(const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out) {
        auto& me = self(p);
        if (!me.engine) return;
        const uint32_t count = in ? in->size(in) : 0;
        for (uint32_t i = 0; i < count; ++i)
            if (const auto change = me.readParameter(*in->get(in, i))) me.engine->parameters().set(change->first, change->second);
        me.sendEdits(out);
        me.restartIfNeeded();
    }

    static uint32_t countPorts(const clap_plugin_t* p, bool isInput) {
        return static_cast<uint32_t>((isInput ? self(p).inputPorts : self(p).outputPorts).size());
    }

    static bool portInfo(const clap_plugin_t* p, uint32_t index, bool isInput, clap_audio_port_info_t* info) {
        const auto& ports = isInput ? self(p).inputPorts : self(p).outputPorts;
        const auto& others = isInput ? self(p).outputPorts : self(p).inputPorts;
        if (index >= ports.size()) return false;
        const auto& bus = *ports[index].bus;
        *info = {};
        info->id = hashHostId(bus.id);
        copyText(info->name, sizeof info->name, bus.id);
        info->flags = bus.main ? CLAP_AUDIO_PORT_IS_MAIN : 0;
        info->channel_count = static_cast<uint32_t>(bus.channels);
        info->port_type = bus.channels == 1 ? CLAP_PORT_MONO : CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        if (bus.main && !others.empty() && others[0].bus->main && others[0].bus->channels == bus.channels)
            info->in_place_pair = hashHostId(others[0].bus->id);
        return true;
    }

    static uint32_t countNotePorts(const clap_plugin_t* p, bool isInput) {
        return static_cast<uint32_t>((isInput ? self(p).midiInputs : self(p).midiOutputs).size());
    }

    static bool notePortInfo(const clap_plugin_t* p, uint32_t index, bool isInput, clap_note_port_info_t* info) {
        const auto& ports = isInput ? self(p).midiInputs : self(p).midiOutputs;
        if (index >= ports.size()) return false;
        *info = {};
        info->id = hashHostId(ports[index]->id);
        info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;
        copyText(info->name, sizeof info->name, ports[index]->id);
        return true;
    }

    // Without a graph the state is only passed through, so that nothing is lost.
    static bool save(const clap_plugin_t* p, const clap_ostream_t* stream) {
        return guarded([&] {
            auto& me = self(p);
            const auto bytes = me.session ? me.session->save() : me.untouchedState;
            if (!bytes) return false;
            for (size_t done = 0; done < bytes->size();) {
                const auto written = stream->write(stream, bytes->data() + done, bytes->size() - done);
                if (written <= 0) return false;
                done += static_cast<size_t>(written);
            }
            return true;
        });
    }

    static bool load(const clap_plugin_t* p, const clap_istream_t* stream) {
        return guarded([&] {
            auto& me = self(p);
            std::vector<std::byte> bytes;
            for (;;) {
                constexpr size_t step = 64 * 1024;
                const size_t before = bytes.size();
                bytes.resize(before + step);
                const auto count = stream->read(stream, bytes.data() + before, step);
                if (count < 0) return false;
                bytes.resize(before + static_cast<size_t>(count));
                if (count == 0) break;
            }
            if (!me.session) {
                me.untouchedState = std::move(bytes);
                return true;
            }
            std::string message;
            const bool readable = me.session->restore(bytes, message);
            me.stateReplaced();
            me.bridge->stateRestored(readable ? std::nullopt : std::optional(message));
            return readable;
        });
    }

    const PluginBundle& bundle;
    const clap_host_t* const host;
    clap_plugin_t plugin{};
    const clap_host_params_t* hostParams = nullptr;
    const clap_host_latency_t* hostLatency = nullptr;
    const clap_host_tail_t* hostTail = nullptr;
    const clap_host_state_t* hostState = nullptr;

    std::unique_ptr<Engine> engine;  // Null without a usable graph.
    std::optional<Session> session;
    std::optional<Presets> presets;  // There when the session is.
    std::optional<std::vector<std::byte>> untouchedState;
    std::unordered_map<clap_id, size_t> parameterByHostId;
    std::vector<AudioPort> inputPorts, outputPorts;  // In the order the host sees.
    std::vector<const Bus*> midiInputs, midiOutputs;

    double sampleRate = 48000;
    int reportedLatency = 0;
    std::atomic<bool> active{false};
    std::atomic<bool> offline{false};
    std::atomic<bool> restartRequested{false};

    // Audio thread.
    std::vector<HostInput> inputs, inputsNow;
    std::vector<HostOutput> outputs, outputsNow;
    std::vector<ParameterEvent> events;
    std::vector<MidiEvent> midi;        // In time order. What is late for a buffer stays for the next one.
    std::vector<MidiEvent> midiOutput;  // Of one run.
    uint64_t clock = 0;                 // All samples so far.
    double tempo = 120;
    std::optional<double> beat;
    Transport transportNow;
    int64_t reportedTail = 0;

    Latest<Transport> transport;  // From the audio thread to the screen.
    Ring<uint64_t> playedMidi;    // The same way: the clock's lower 40 bits, then the three bytes.
    uint64_t shownMidi = 0;       // Up to where the screen has them.
    MidiQueue screenMidi;

    EditQueue edits;
    void* screen = nullptr;
    void(CLAP_ABI* sendToScreen)(void* context, const char* text, size_t size) = nullptr;  // Null without a screen.
#if defined(REACT2AP_HAS_WINDOW)
    std::unique_ptr<WebScreen> web;  // Only while the window is open.
    ScreenSize windowSize_;  // In pixels of the page.
    double scale = WebScreen::systemScale();
    bool hostChoseSize = false;  // Since the last request for a size.
#if defined(__linux__)
    std::optional<clap_id> frameTimer;  // While the window is open, as the next one.
    std::optional<int> watched;         // The socket, when the host watches it.
#endif
#endif
    std::optional<Bridge> bridge;  // Last, because it uses the members above until its end.
};

}  // namespace

const clap_plugin_t* createClapPlugin(const PluginBundle& bundle, const clap_host_t* host) {
    return (new ClapPlugin(bundle, host))->interface();
}

}  // namespace react2ap
