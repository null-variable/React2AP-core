#pragma once

// Loads the built plugin and drives it the way a host does.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "clap/clap.h"
#include "doctest/doctest.h"
#include "graph_json.h"
#include "system.h"

namespace react2ap::test {

namespace fs = std::filesystem;

struct ParamChange {
    uint32_t time;
    std::string id;
    double value;
};

class Host {
public:
    // `ownBlocks` is a library that the plugin gets under the name `ownName`.
    explicit Host(const std::string& graphJson, bool offline = false, const char* ownBlocks = nullptr,
                  const char* ownName = nullptr) {
        folder = fs::temp_directory_path() / ("react2ap-clap-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
        fs::create_directories(folder / "Contents" / "Resources");
        std::ofstream(folder / "Contents" / "Resources" / "graph.json", std::ios::binary) << graphJson;

        if (ownBlocks) fs::copy_file(ownBlocks, folder / "Contents" / "Resources" / ownName);
        std::string problem;
        library = openLibrary(REACT2AP_CLAP_BINARY, problem);
        REQUIRE_MESSAGE(library, problem);
        entry = static_cast<const clap_plugin_entry_t*>(findSymbol(library, "clap_entry"));
        REQUIRE(entry);
        REQUIRE(entry->init(folder.string().c_str()));
        factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
        REQUIRE(factory);

        host.clap_version = CLAP_VERSION;
        host.host_data = this;
        host.name = "Test";
        host.vendor = host.url = "";
        host.version = "1";
        host.get_extension = [](const clap_host_t*, const char* id) -> const void* {
            static const clap_host_latency_t latency{[](const clap_host_t* h) { ++of(h).latencyChanges; }};
            static const clap_host_log_t log{[](const clap_host_t* h, clap_log_severity, const char* text) { of(h).logged = text; }};
            static const clap_host_params_t params{[](const clap_host_t* h, clap_param_rescan_flags) { ++of(h).rescans; },
                                                   [](const clap_host_t*, clap_id, clap_param_clear_flags) {},
                                                   [](const clap_host_t* h) { ++of(h).flushRequests; }};
            static const clap_host_state_t state{[](const clap_host_t* h) { ++of(h).dirty; }};
            static const clap_host_gui_t gui{[](const clap_host_t*) {},
                                             [](const clap_host_t* h, uint32_t width, uint32_t height) {
                                                 return of(h).resize && of(h).resize(width, height);
                                             },
                                             [](const clap_host_t*) { return false; }, [](const clap_host_t*) { return false; },
                                             [](const clap_host_t*, bool) {}};
            static const clap_host_timer_support_t timer{[](const clap_host_t* h, uint32_t, clap_id* added) {
                                                             of(h).timers.push_back(*added = ++of(h).lastTimer);
                                                             return true;
                                                         },
                                                         [](const clap_host_t* h, clap_id old) { return std::erase(of(h).timers, old) > 0; }};
            static const clap_host_posix_fd_support_t descriptor{
                [](const clap_host_t* h, int added, clap_posix_fd_flags_t) {
                    of(h).descriptors.push_back(added);
                    return true;
                },
                [](const clap_host_t*, int, clap_posix_fd_flags_t) { return true; },
                [](const clap_host_t* h, int old) { return std::erase(of(h).descriptors, old) > 0; }};
            if (!std::strcmp(id, CLAP_EXT_TIMER_SUPPORT)) return &timer;
            if (!std::strcmp(id, CLAP_EXT_POSIX_FD_SUPPORT)) return &descriptor;
            if (!std::strcmp(id, CLAP_EXT_GUI)) return &gui;
            if (!std::strcmp(id, CLAP_EXT_STATE)) return &state;
            if (!std::strcmp(id, CLAP_EXT_LATENCY)) return &latency;
            if (!std::strcmp(id, CLAP_EXT_LOG)) return &log;
            if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &params;
            return nullptr;
        };
        host.request_restart = [](const clap_host_t* h) { ++of(h).restarts; };
        host.request_process = [](const clap_host_t*) {};
        host.request_callback = [](const clap_host_t* h) { ++of(h).callbackRequests; };
        if (factory->get_plugin_count(factory) == 0) return;
        plugin = factory->create_plugin(factory, &host, factory->get_plugin_descriptor(factory, 0)->id);
        REQUIRE(plugin);
        REQUIRE(plugin->init(plugin));
        if (offline) CHECK(extension<clap_plugin_render_t>(CLAP_EXT_RENDER)->set(plugin, CLAP_RENDER_OFFLINE));
    }

    ~Host() {
        if (plugin) {
            deactivate();
            plugin->destroy(plugin);
        }
        entry->deinit();
        closeLibrary(library);
        std::error_code error;
        fs::remove_all(folder, error);
    }

    template <typename Extension>
    const Extension* extension(const char* id) const {
        const auto* found = static_cast<const Extension*>(plugin->get_extension(plugin, id));
        REQUIRE(found);
        return found;
    }

    void activate(uint32_t maxFrames = 512) {
        REQUIRE(plugin->activate(plugin, 48000, 1, maxFrames));
        REQUIRE(plugin->start_processing(plugin));
        active = true;
    }

    void deactivate() {
        if (!std::exchange(active, false)) return;
        plugin->stop_processing(plugin);
        plugin->deactivate(plugin);
    }

    // The left channel for a constant input, in buffers of `size`.
    std::vector<float> run(float input, uint32_t length, uint32_t size, const std::vector<ParamChange>& changes = {}) {
        std::vector<float> left(length, input), right(length, input), out(length, 9), other(length, 9);
        size_t next = 0;
        for (uint32_t start = 0; start < length; start += size) {
            const uint32_t frames = std::min(size, length - start);
            std::vector<clap_event_param_value_t> events;
            for (; next < changes.size() && changes[next].time < start + frames; ++next) {
                clap_event_param_value_t e{};
                e.header = {sizeof e, changes[next].time - start, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
                e.param_id = hashHostId(changes[next].id);
                e.note_id = e.port_index = e.channel = e.key = -1;
                e.value = changes[next].value;
                events.push_back(e);
            }
            std::vector<clap_event_midi_t> notes;
            for (auto note : midiIn) {
                if (note.header.time < start || note.header.time >= start + frames) continue;
                note.header.time -= start;
                notes.push_back(note);
            }
            std::vector<const clap_event_header_t*> headers;
            for (const auto& e : events) headers.push_back(&e.header);
            for (const auto& e : notes) headers.push_back(&e.header);
            std::stable_sort(headers.begin(), headers.end(), [](const auto* a, const auto* b) { return a->time < b->time; });
            const clap_input_events_t in{&headers,
                                         [](const clap_input_events_t* list) {
                                             return static_cast<uint32_t>(static_cast<const decltype(headers)*>(list->ctx)->size());
                                         },
                                         [](const clap_input_events_t* list, uint32_t i) {
                                             return (*static_cast<const decltype(headers)*>(list->ctx))[i];
                                         }};
            bufferStart = start;
            const auto taken = outputEvents();
            float* inputs[] = {left.data() + start, right.data() + start};
            float* outputs[] = {out.data() + start, other.data() + start};
            const clap_audio_buffer_t inBuffer{inputs, nullptr, 2, 0, 0};
            clap_audio_buffer_t outBuffer{outputs, nullptr, 2, 0, 0};
            const clap_process_t data{-1, frames, transport, &inBuffer, &outBuffer, 1, 1, &in, &taken};
            status = plugin->process(plugin, &data);
        }
        return out;
    }

    void flush() {
        const auto taken = outputEvents();
        extension<clap_plugin_params_t>(CLAP_EXT_PARAMS)->flush(plugin, nullptr, &taken);
    }

    // In pieces, as some hosts do.
    std::string save() const {
        std::string bytes;
        const clap_ostream_t stream{&bytes, [](const clap_ostream_t* s, const void* data, uint64_t size) {
                                        const auto count = std::min<uint64_t>(size, 100);
                                        static_cast<std::string*>(s->ctx)->append(static_cast<const char*>(data), count);
                                        return static_cast<int64_t>(count);
                                    }};
        REQUIRE(extension<clap_plugin_state_t>(CLAP_EXT_STATE)->save(plugin, &stream));
        return bytes;
    }

    bool load(std::string bytes) const {
        const clap_istream_t stream{&bytes, [](const clap_istream_t* s, void* data, uint64_t size) {
                                        auto& left = *static_cast<std::string*>(s->ctx);
                                        const auto count = std::min<size_t>({static_cast<size_t>(size), left.size(), 77});
                                        std::memcpy(data, left.data(), count);
                                        left.erase(0, count);
                                        return static_cast<int64_t>(count);
                                    }};
        return extension<clap_plugin_state_t>(CLAP_EXT_STATE)->load(plugin, &stream);
    }

    double value(const std::string& id) const {
        double result = -1;
        CHECK(extension<clap_plugin_params_t>(CLAP_EXT_PARAMS)->get_value(plugin, hashHostId(id), &result));
        return result;
    }

    static Host& of(const clap_host_t* h) { return *static_cast<Host*>(h->host_data); }

    const clap_plugin_factory_t* factory = nullptr;
    const clap_plugin_t* plugin = nullptr;
    clap_process_status status = CLAP_PROCESS_ERROR;
    int latencyChanges = 0, restarts = 0, rescans = 0, dirty = 0;
    std::atomic<int> flushRequests{0}, callbackRequests{0};  // Also from other threads.
    size_t room = SIZE_MAX;                                  // How many more events the host takes.
    std::vector<std::pair<uint16_t, clap_id>> sentEvents;    // Types and parameters.
    std::vector<double> sentValues;                          // Of the value events.
    std::string logged;
    std::function<bool(uint32_t width, uint32_t height)> resize;  // Refuses while empty.
    std::vector<clap_id> timers;   // Registered now, as the next ones. The test has to call the plugin.
    std::vector<int> descriptors;
    clap_id lastTimer = 0;
    fs::path folder;  // The plugin's bundle.
    const clap_event_transport_t* transport = nullptr;  // For every buffer.
    std::vector<clap_event_midi_t> midiIn, midiOut;     // Timed from the start of a run.

private:
    clap_output_events_t outputEvents() {
        // Before the call, because the plugin hands over its events on the audio thread.
        constexpr size_t mostEvents = 8192;
        sentEvents.reserve(sentEvents.size() + mostEvents);
        sentValues.reserve(sentValues.size() + mostEvents);
        midiOut.reserve(midiOut.size() + mostEvents);
        return {this, [](const clap_output_events_t* list, const clap_event_header_t* header) {
                    auto& me = *static_cast<Host*>(list->ctx);
                    if (me.room == 0) return false;
                    --me.room;
                    if (header->type == CLAP_EVENT_PARAM_VALUE) {
                        const auto& event = *reinterpret_cast<const clap_event_param_value_t*>(header);
                        me.sentEvents.emplace_back(header->type, event.param_id);
                        me.sentValues.push_back(event.value);
                    } else if (header->type == CLAP_EVENT_MIDI) {
                        me.midiOut.push_back(*reinterpret_cast<const clap_event_midi_t*>(header));
                        me.midiOut.back().header.time += me.bufferStart;
                    } else {
                        const auto& event = *reinterpret_cast<const clap_event_param_gesture_t*>(header);
                        me.sentEvents.emplace_back(header->type, event.param_id);
                    }
                    return true;
                }};
    }

    void* library = nullptr;
    const clap_plugin_entry_t* entry = nullptr;
    clap_host_t host{};
    bool active = false;
    uint32_t bufferStart = 0;
};

inline clap_event_midi_t midiEvent(uint32_t time, uint8_t status, uint8_t data1, uint8_t data2) {
    return {{sizeof(clap_event_midi_t), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0}, 0, {status, data1, data2}};
}

// A gain with the parameters level, bypass and mode.
inline Document leveled() {
    Document d;
    d.parameters = floatParam("level", "dB", "-60", "0") + "," +
                   replaceAll(boolParam("bypass", true), R"("flags":[])", R"("flags":["bypass"])") + "," +
                   choiceParam("mode", R"("soft","warm")", "warm");
    d.nodes = node("g", "gain", R"("db":{"param":"level"})");
    d.edges = edge("input_main:out", "g:in") + "," + edge("g:out", "output_main:in");
    return d;
}

// Also passes MIDI from the bus "keys" to the bus "keys".
inline std::string midiThrough(Document d = leveled()) {
    d.nodes += R"(,{"id":"input_keys","type":"busIn","version":1,"bypass":null,"settings":{"bus":{"const":"keys"}}})"
               R"(,{"id":"output_keys","type":"busOut","version":1,"bypass":null,"settings":{"bus":{"const":"keys"}}})";
    d.edges += "," + edge("input_keys:midiOut", "output_keys:midiIn");
    const auto json = replaceAll(d.json(), "aufx", "aumf");
    return replaceAll(json, R"("buses":[)", R"("buses":[{"id":"keys","direction":"in","kind":"midi","main":false},)"
                                               R"({"id":"keys","direction":"out","kind":"midi","main":false},)");
}

inline std::vector<std::pair<uint32_t, int>> timesAndKeys(const std::vector<clap_event_midi_t>& events) {
    std::vector<std::pair<uint32_t, int>> result;
    for (const auto& event : events) result.emplace_back(event.header.time, event.data[1]);
    return result;
}

}  // namespace react2ap::test
