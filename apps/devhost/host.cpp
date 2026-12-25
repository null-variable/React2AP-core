#include "host.h"

#if defined(__linux__)
#include <poll.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <numbers>
#include <optional>
#include <string_view>
#include <utility>

#include "clapwrapper/wrapper_host.h"
#include "engine/block_library.h"
#include "formats/clap_plugin.h"
#include "platform/files.h"

namespace react2ap {
namespace {

constexpr uint32_t maxFrames = 512;  // Longer buffers are cut.
constexpr size_t maxMidi = 1024;
constexpr double maxFileSeconds = 60;
constexpr float signalLevel = 0.25f;  // About -12 dB.
constexpr double sineFrequency = 440;

struct Port {
    uint32_t channels = 0;
    bool isMain = false;
    std::array<std::array<float, maxFrames>, 2> samples{};
    std::array<float*, 2> pointers{};
};

}  // namespace

struct DevHost::Instance {
    Instance(DevHost& newOwner, PluginBundle newBundle) : owner(newOwner), bundle(std::move(newBundle)) {
        const auto& info = bundle.info;
        bundle.descriptor.clap_version = CLAP_VERSION;
        bundle.descriptor.id = info.id.c_str();
        bundle.descriptor.name = info.name.c_str();
        bundle.descriptor.vendor = info.vendor.c_str();
        bundle.descriptor.version = info.version.c_str();

        host.clap_version = CLAP_VERSION;
        host.host_data = this;
        host.name = "React2AP";
        host.vendor = host.url = host.version = "";
        host.get_extension = [](const clap_host_t*, const char* id) { return extension(id); };
        host.request_restart = [](const clap_host_t* h) { of(h).wantsRestart = true; };
        host.request_process = [](const clap_host_t*) {};  // It never stops.
        host.request_callback = [](const clap_host_t* h) { of(h).wantsCall = true; };
        plugin = createClapPlugin(bundle, &host);
    }

    ~Instance() {
        if (isActive) plugin->deactivate(plugin);
        plugin->destroy(plugin);
    }

    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;

    static Instance& of(const clap_host_t* h) { return *static_cast<Instance*>(h->host_data); }

    static const void* extension(std::string_view id) {
        static constexpr clap_host_params_t params{[](const clap_host_t*, clap_param_rescan_flags) {},
                                                   [](const clap_host_t*, clap_id, clap_param_clear_flags) {},
                                                   [](const clap_host_t* h) { of(h).wantsFlush = true; }};
        static constexpr clap_host_gui_t gui{[](const clap_host_t*) {},
                                             [](const clap_host_t* h, uint32_t width, uint32_t height) {
                                                 return of(h).owner.resize({width, height});
                                             },
                                             [](const clap_host_t*) { return false; },
                                             [](const clap_host_t*) { return false; }, [](const clap_host_t*, bool) {}};
        // From this the plugin knows that it is not in a DAW.
        static constexpr clap_wrapper_host_information_t wrapper{[](const clap_host_t* h) { return of(h).owner.format.c_str(); },
                                                                 [](const clap_host_t* h) { return h->name; }};
        // The plugin only logs why it has no engine.
        static constexpr clap_host_log_t log{[](const clap_host_t* h, clap_log_severity severity, const char* message) {
            if (severity >= CLAP_LOG_ERROR) of(h).problem = message;
        }};
#if defined(__linux__)
        static constexpr clap_host_timer_support_t timer{
            [](const clap_host_t* h, uint32_t milliseconds, clap_id* added) {
                const auto period = std::chrono::milliseconds(milliseconds);
                *added = ++of(h).lastTimer;
                of(h).timers.push_back({*added, period, std::chrono::steady_clock::now() + period});
                return true;
            },
            [](const clap_host_t* h, clap_id old) {
                return std::erase_if(of(h).timers, [&](const Timer& known) { return known.id == old; }) > 0;
            }};
        static constexpr clap_host_posix_fd_support_t descriptor{
            [](const clap_host_t* h, int added, clap_posix_fd_flags_t) {
                of(h).descriptors.push_back(added);
                return true;
            },
            [](const clap_host_t*, int, clap_posix_fd_flags_t) { return true; },
            [](const clap_host_t* h, int old) { return std::erase(of(h).descriptors, old) > 0; }};
        if (id == CLAP_EXT_TIMER_SUPPORT) return &timer;
        if (id == CLAP_EXT_POSIX_FD_SUPPORT) return &descriptor;
#endif
        if (id == CLAP_EXT_LOG) return &log;
        if (id == CLAP_EXT_PARAMS) return &params;
        if (id == CLAP_EXT_GUI) return &gui;
        if (id == CLAP_WRAPPER_HOST_INFORMATION) return &wrapper;
        return nullptr;
    }

    template <typename Extension>
    const Extension* find(const char* id) const {
        return static_cast<const Extension*>(plugin->get_extension(plugin, id));
    }

    void findPorts() {
        const auto* audioPorts = find<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS);
        for (const bool isInput : {true, false}) {
            auto& ports = isInput ? inputs : outputs;
            ports.resize(audioPorts->count(plugin, isInput));
            for (uint32_t i = 0; i < ports.size(); ++i) {
                clap_audio_port_info_t port{};
                audioPorts->get(plugin, i, isInput, &port);
                ports[i].channels = std::min(port.channel_count, 2u);
                ports[i].isMain = (port.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0;
                ports[i].pointers = {ports[i].samples[0].data(), ports[i].samples[1].data()};
                clap_audio_buffer_t buffer{};
                buffer.data32 = ports[i].pointers.data();
                buffer.channel_count = ports[i].channels;
                (isInput ? inputBuffers : outputBuffers).push_back(buffer);
            }
        }
        const auto* notePorts = find<clap_plugin_note_ports_t>(CLAP_EXT_NOTE_PORTS);
        takesMidi = notePorts && notePorts->count(plugin, true) > 0;
        midi.reserve(maxMidi);
    }

    std::vector<std::byte> save() const {
        std::vector<std::byte> bytes;
        const clap_ostream_t stream{&bytes, [](const clap_ostream_t* s, const void* data, uint64_t size) {
                                        const auto* from = static_cast<const std::byte*>(data);
                                        auto& to = *static_cast<std::vector<std::byte>*>(s->ctx);
                                        to.insert(to.end(), from, from + size);
                                        return static_cast<int64_t>(size);
                                    }};
        if (!find<clap_plugin_state_t>(CLAP_EXT_STATE)->save(plugin, &stream)) bytes.clear();
        return bytes;
    }

    bool restore(std::span<const std::byte> bytes) const {
        const clap_istream_t stream{&bytes, [](const clap_istream_t* s, void* data, uint64_t size) {
                                        auto& left = *static_cast<std::span<const std::byte>*>(s->ctx);
                                        const auto count = std::min<size_t>(static_cast<size_t>(size), left.size());
                                        std::copy_n(left.begin(), count, static_cast<std::byte*>(data));
                                        left = left.subspan(count);
                                        return static_cast<int64_t>(count);
                                    }};
        return find<clap_plugin_state_t>(CLAP_EXT_STATE)->load(plugin, &stream);
    }

#if defined(__linux__)
    struct Timer {
        clap_id id;
        std::chrono::milliseconds period;
        std::chrono::steady_clock::time_point next;
    };

    // The plugin may add and remove both while it is called.
    void runEvents() {
        for (const int watched : std::vector(descriptors)) {
            pollfd wanted{watched, POLLIN, 0};
            if (std::find(descriptors.begin(), descriptors.end(), watched) == descriptors.end() || poll(&wanted, 1, 0) <= 0) continue;
            find<clap_plugin_posix_fd_support_t>(CLAP_EXT_POSIX_FD_SUPPORT)->on_fd(plugin, watched, CLAP_POSIX_FD_READ);
        }
        const auto now = std::chrono::steady_clock::now();
        for (const auto& due : std::vector(timers)) {
            const auto known = std::find_if(timers.begin(), timers.end(), [&](const Timer& timer) { return timer.id == due.id; });
            if (known == timers.end() || known->next > now) continue;
            known->next = now + known->period;
            find<clap_plugin_timer_support_t>(CLAP_EXT_TIMER_SUPPORT)->on_timer(plugin, due.id);
        }
    }

    std::vector<Timer> timers;
    std::vector<int> descriptors;
    clap_id lastTimer = 0;
#endif

    DevHost& owner;
    PluginBundle bundle;
    clap_host_t host{};
    const clap_plugin_t* plugin = nullptr;
    std::string problem;  // Why the plugin stays silent.
    bool isActive = false;
    bool takesMidi = false;
    std::atomic<bool> wantsRestart{false}, wantsCall{false}, wantsFlush{false};

    // Audio thread.
    std::vector<Port> inputs, outputs;
    std::vector<clap_audio_buffer_t> inputBuffers, outputBuffers;
    std::vector<clap_event_midi_t> midi;
};

DevHost::DevHost(std::function<bool(ScreenSize)> newResize, std::string newFormat)
    : resize(std::move(newResize)), format(std::move(newFormat)) {}
DevHost::~DevHost() = default;

const clap_plugin_t* DevHost::plugin() const { return instance ? instance->plugin : nullptr; }
const PluginInfo& DevHost::info() const { return instance->bundle.info; }
bool DevHost::takesMidi() const { return instance && instance->takesMidi; }
std::vector<std::byte> DevHost::state() const { return instance->save(); }
bool DevHost::setState(std::span<const std::byte> bytes) { return instance->restore(bytes); }

std::vector<GraphError> DevHost::load(const std::filesystem::path& folder) {
    const auto bytes = readBytes(folder / "graph.json");
    if (!bytes) return {{"E_IO", "", "Cannot read " + toUtf8(folder / "graph.json")}};
    std::vector<GraphError> errors;
    auto library = loadOwnBlocks(folder, errors, format == "devhost");  // The app does not load its files again.
    if (!errors.empty()) return errors;
    auto parsed = parseGraph({reinterpret_cast<const char*>(bytes->data()), bytes->size()}, std::move(library));
    if (!parsed.graph) return parsed.errors;

    PluginBundle bundle;
    bundle.resources = folder;
    bundle.info = parsed.graph->plugin;
    bundle.graph = std::move(parsed.graph);
    auto next = std::make_unique<Instance>(*this, std::move(bundle));
    if (!next->plugin->init(next->plugin)) return {{"E_INTERNAL", "", "The plugin does not start"}};
    if (!next->problem.empty()) return {{"E_SCHEMA", "graph", next->problem}};
    next->findPorts();
    if (instance && instance->bundle.info.id == next->bundle.info.id)
        if (const auto state = instance->save(); !state.empty()) next->restore(state);
    prepare(*next);
    {
        const std::lock_guard lock(audio);
        std::swap(instance, next);
    }
    return {};
}

// Not for the instance that process() uses, unless the lock is held.
void DevHost::prepare(Instance& target) const {
    const auto* plugin = target.plugin;
    if (std::exchange(target.isActive, false)) plugin->deactivate(plugin);
    target.wantsRestart = false;
    if (sampleRate > 0) target.isActive = plugin->activate(plugin, sampleRate, 1, maxFrames);
}

void DevHost::setSampleRate(double rate) { wantedRate = rate; }

void DevHost::update() {
    if (const double rate = wantedRate; rate != sampleRate) {
        const std::lock_guard lock(audio);
        sampleRate = rate;
        fitFile();
        if (instance) prepare(*instance);
    }
    if (!instance) return;
    if (instance->wantsRestart) {
        const std::lock_guard lock(audio);
        prepare(*instance);
    }
    // While it is active, process() takes the changes.
    if (instance->wantsFlush.exchange(false) && !instance->isActive) {
        const clap_input_events_t none{nullptr, [](const clap_input_events_t*) { return 0u; },
                                       [](const clap_input_events_t*, uint32_t) -> const clap_event_header_t* { return nullptr; }};
        const clap_output_events_t all{nullptr, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};
        instance->find<clap_plugin_params_t>(CLAP_EXT_PARAMS)->flush(instance->plugin, &none, &all);
    }
    if (instance->wantsCall.exchange(false)) instance->plugin->on_main_thread(instance->plugin);
#if defined(__linux__)
    instance->runEvents();
#endif
}

bool DevHost::setFile(const std::filesystem::path& path, std::string& message) {
    const auto bytes = readBytes(path);
    if (!bytes) {
        message = "Cannot read " + toUtf8(path);
        return false;
    }
    auto sound = decodeImpulse(*bytes, message, maxFileSeconds);
    if (!sound) return false;
    const std::lock_guard lock(audio);
    file = std::move(sound);
    fitFile();
    signal = Signal::file;
    return true;
}

void DevHost::fitFile() {
    loopPosition = 0;
    if (!file || sampleRate <= 0) return;
    const auto from = std::round(file->sampleRate), to = std::round(sampleRate);
    for (size_t c = 0; c < loop.size(); ++c) {
        const auto& channel = file->channels[std::min(c, file->channels.size() - 1)];
        const auto length = static_cast<size_t>(std::ceil(static_cast<double>(channel.size()) * to / from));
        loop[c] = from == to ? channel : resample(channel, from, to, length);
    }
}

// ---- Audio

void DevHost::fillInput(const std::array<const float*, 2>& input, uint32_t start, uint32_t frames) {
    auto& [left, right] = source;
    const auto kind = signal.load();
    for (uint32_t i = 0; i < frames; ++i) {
        float a = 0, b = 0;
        if (kind == Signal::sine) {
            a = b = signalLevel * static_cast<float>(std::sin(2 * std::numbers::pi * phase));
            phase += sineFrequency / sampleRate;
            phase -= std::floor(phase);
        } else if (kind == Signal::noise) {
            noise ^= noise << 13;
            noise ^= noise >> 17;
            noise ^= noise << 5;
            a = b = signalLevel * (static_cast<float>(noise) / 2147483648.0f - 1);
        } else if (kind == Signal::file && !loop[0].empty()) {
            a = loop[0][loopPosition];
            b = loop[1][loopPosition];
            if (++loopPosition == loop[0].size()) loopPosition = 0;
        } else if (kind == Signal::device && input[0]) {
            a = input[0][start + i];
            b = input[1] ? input[1][start + i] : a;
        }
        left[i] = a;
        right[i] = b;
    }
}

clap_event_transport_t DevHost::transportNow() const {
    clap_event_transport_t event{};
    event.header = {sizeof event, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
    event.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE |
                  CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
    if (isPlaying) event.flags |= CLAP_TRANSPORT_IS_PLAYING;
    const auto toFixed = [](double value, int64_t factor) {
        return static_cast<int64_t>(std::llround(value * static_cast<double>(factor)));
    };
    const double bar = std::floor(beats / 4);
    event.song_pos_beats = toFixed(beats, CLAP_BEATTIME_FACTOR);
    event.song_pos_seconds = toFixed(seconds, CLAP_SECTIME_FACTOR);
    event.tempo = tempo;
    event.bar_start = toFixed(bar * 4, CLAP_BEATTIME_FACTOR);
    event.bar_number = static_cast<int32_t>(bar);
    event.tsig_num = event.tsig_denom = 4;
    return event;
}

void DevHost::process(const std::array<const float*, 2>& input, const std::array<float*, 2>& output, uint32_t frames,
                      std::span<const MidiBytes> midi) {
    for (auto* channel : output)
        if (channel) std::fill_n(channel, frames, 0.0f);
    const std::unique_lock lock(audio, std::try_to_lock);
    if (!lock || !instance || !instance->isActive || wantedRate != sampleRate) return;
    auto& me = *instance;

    me.midi.clear();
    if (me.takesMidi)
        for (const auto& bytes : midi.first(std::min(midi.size(), maxMidi))) {
            clap_event_midi_t event{};
            event.header = {sizeof event, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
            std::copy(bytes.begin(), bytes.end(), event.data);
            me.midi.push_back(event);
        }
    if (const bool on = playing; std::exchange(isPlaying, on) != on) beats = seconds = 0;

    const clap_input_events_t in{&me.midi,
                                 [](const clap_input_events_t* list) {
                                     return static_cast<uint32_t>(static_cast<const std::vector<clap_event_midi_t>*>(list->ctx)->size());
                                 },
                                 [](const clap_input_events_t* list, uint32_t i) {
                                     return &(*static_cast<const std::vector<clap_event_midi_t>*>(list->ctx))[i].header;
                                 }};
    // Nothing records the edits, and the screen shows the MIDI that the plugin sends.
    const clap_output_events_t out{nullptr, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};

    for (uint32_t start = 0; start < frames; start += maxFrames) {
        const uint32_t count = std::min(maxFrames, frames - start);
        fillInput(input, start, count);
        // Side chains stay silent. The plugin may have written to them, so they are cleared each time.
        for (auto& port : me.inputs) {
            for (size_t c = 0; c < 2; ++c) {
                if (port.isMain) std::copy_n(source[c].begin(), count, port.samples[c].begin());
                else std::fill_n(port.samples[c].begin(), count, 0.0f);
            }
            if (port.isMain && port.channels == 1)
                for (uint32_t i = 0; i < count; ++i) port.samples[0][i] = (source[0][i] + source[1][i]) / 2;
        }
        const auto transport = transportNow();
        const clap_process_t data{-1, count, &transport, me.inputBuffers.data(), me.outputBuffers.data(),
                                  static_cast<uint32_t>(me.inputBuffers.size()), static_cast<uint32_t>(me.outputBuffers.size()),
                                  &in, &out};
        me.plugin->process(me.plugin, &data);
        me.midi.clear();
        if (isPlaying) {
            const double elapsed = count / sampleRate;
            seconds += elapsed;
            beats += elapsed * tempo / 60;
        }

        const auto main = std::find_if(me.outputs.begin(), me.outputs.end(), [](const Port& port) { return port.isMain; });
        if (main == me.outputs.end()) continue;
        // A graph that is being worked on may get very loud.
        const auto safe = [](float x) { return std::isfinite(x) ? std::clamp(x, -1.0f, 1.0f) : 0.0f; };
        const auto& left = main->samples[0];
        const auto& right = main->samples[main->channels == 1 ? 0 : 1];
        for (uint32_t i = 0; i < count; ++i) {
            if (output[0]) output[0][start + i] = safe(output[1] ? left[i] : (left[i] + right[i]) / 2);
            if (output[1]) output[1][start + i] = safe(right[i]);
        }
    }
}

}  // namespace react2ap
