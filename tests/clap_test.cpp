// Loads the built plugin and drives it the way a host does.
#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "clap/clap.h"
#include "doctest/doctest.h"
#include "graph_json.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

namespace fs = std::filesystem;

// AddressSanitizer keeps the globals of an unloaded library registered, and then takes the library for
// a second definition of itself when it is loaded again. The other builds do unload it.
#if defined(__SANITIZE_ADDRESS__)
constexpr int loadFlags = RTLD_LOCAL | RTLD_NOW | RTLD_NODELETE;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
constexpr int loadFlags = RTLD_LOCAL | RTLD_NOW | RTLD_NODELETE;
#else
constexpr int loadFlags = RTLD_LOCAL | RTLD_NOW;
#endif
#else
constexpr int loadFlags = RTLD_LOCAL | RTLD_NOW;
#endif

struct ParamChange {
    uint32_t time;
    std::string id;
    double value;
};

class Host {
public:
    explicit Host(const std::string& graphJson, bool offline = false) {
        folder = fs::temp_directory_path() / ("react2ap-clap-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
        fs::create_directories(folder / "Contents" / "Resources");
        std::ofstream(folder / "Contents" / "Resources" / "graph.json", std::ios::binary) << graphJson;

        library = dlopen(REACT2AP_CLAP_BINARY, loadFlags);
        REQUIRE_MESSAGE(library, dlerror());
        entry = static_cast<const clap_plugin_entry_t*>(dlsym(library, "clap_entry"));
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
                                                   [](const clap_host_t*) {}};
            if (!std::strcmp(id, CLAP_EXT_LATENCY)) return &latency;
            if (!std::strcmp(id, CLAP_EXT_LOG)) return &log;
            if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &params;
            return nullptr;
        };
        host.request_restart = [](const clap_host_t* h) { ++of(h).restarts; };
        host.request_process = [](const clap_host_t*) {};
        host.request_callback = [](const clap_host_t*) {};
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
        dlclose(library);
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
            const clap_input_events_t in{&events,
                                         [](const clap_input_events_t* list) {
                                             return static_cast<uint32_t>(static_cast<const decltype(events)*>(list->ctx)->size());
                                         },
                                         [](const clap_input_events_t* list, uint32_t i) {
                                             return &(*static_cast<const decltype(events)*>(list->ctx))[i].header;
                                         }};
            const clap_output_events_t none{nullptr, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};
            float* inputs[] = {left.data() + start, right.data() + start};
            float* outputs[] = {out.data() + start, other.data() + start};
            const clap_audio_buffer_t inBuffer{inputs, nullptr, 2, 0, 0};
            clap_audio_buffer_t outBuffer{outputs, nullptr, 2, 0, 0};
            const clap_process_t data{-1, frames, nullptr, &inBuffer, &outBuffer, 1, 1, &in, &none};
            status = plugin->process(plugin, &data);
        }
        return out;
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
    int latencyChanges = 0, restarts = 0, rescans = 0;
    std::string logged;

private:
    fs::path folder;
    void* library = nullptr;
    const clap_plugin_entry_t* entry = nullptr;
    clap_host_t host{};
    bool active = false;
};

Document leveled() {
    Document d;
    d.parameters = floatParam("level", "dB", "-60", "0") + "," +
                   replaceAll(boolParam("bypass", true), R"("flags":[])", R"("flags":["bypass"])") + "," +
                   choiceParam("mode", R"("soft","warm")", "warm");
    d.nodes = node("g", "gain", R"("db":{"param":"level"})");
    d.edges = edge("input_main:out", "g:in") + "," + edge("g:out", "output_main:in");
    return d;
}

}  // namespace

TEST_CASE("the clap plugin describes itself") {
    Host host(leveled().json());
    const auto* descriptor = host.factory->get_plugin_descriptor(host.factory, 0);
    CHECK(std::string(descriptor->id) == "com.vendor.myfilter");
    CHECK(std::string(descriptor->name) == "My Filter");
    CHECK(std::string(descriptor->features[0]) == CLAP_PLUGIN_FEATURE_AUDIO_EFFECT);
    CHECK(!host.factory->get_plugin_descriptor(host.factory, 1));

    const auto* ports = host.extension<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS);
    CHECK(ports->count(host.plugin, true) == 1);
    clap_audio_port_info_t port;
    REQUIRE(ports->get(host.plugin, 0, false, &port));
    CHECK(port.channel_count == 2);
    CHECK(port.flags == CLAP_AUDIO_PORT_IS_MAIN);
    CHECK(port.in_place_pair == port.id);

    const auto* params = host.extension<clap_plugin_params_t>(CLAP_EXT_PARAMS);
    REQUIRE(params->count(host.plugin) == 3);
    clap_param_info_t info;
    REQUIRE(params->get_info(host.plugin, 0, &info));
    CHECK(info.id == hashHostId("level"));
    CHECK(info.min_value == 0);
    CHECK(info.max_value == 1);
    CHECK(info.default_value == 1);
    REQUIRE(params->get_info(host.plugin, 1, &info));
    CHECK((info.flags & CLAP_PARAM_IS_BYPASS) != 0);
    REQUIRE(params->get_info(host.plugin, 2, &info));
    CHECK((info.flags & CLAP_PARAM_IS_ENUM) != 0);
    CHECK(info.default_value == 1);
    CHECK(!params->get_info(host.plugin, 3, &info));

    char text[64];
    CHECK(params->value_to_text(host.plugin, hashHostId("level"), 0.5, text, sizeof text));
    CHECK(std::string(text) == "-30.0 dB");
    double value = 0;
    CHECK(params->text_to_value(host.plugin, hashHostId("level"), "-15 dB", &value));
    CHECK(value == doctest::Approx(0.75));
    CHECK(!params->text_to_value(host.plugin, 1, "0", &value));
}

TEST_CASE("the clap plugin follows its parameters") {
    Host host(leveled().json());
    host.activate();
    CHECK(host.run(0.5f, 512, 512).back() == 0.5f);
    CHECK(host.run(1, 4800, 480, {{100, "level", 2.0 / 3}}).back() == doctest::Approx(0.1));
    CHECK(host.value("level") == doctest::Approx(2.0 / 3));
    CHECK(host.run(1, 4800, 480, {{0, "bypass", 1}}).back() == 1);
    CHECK(host.run(0, 96000, 512).back() == 0);
    CHECK(host.status == CLAP_PROCESS_SLEEP);
    host.run(1, 512, 512);
    CHECK(host.status == CLAP_PROCESS_CONTINUE);
}

TEST_CASE("clap events do not depend on the buffer size, however many there are") {
    std::vector<ParamChange> changes;
    for (uint32_t i = 0; i < 6000; ++i) changes.push_back({i / 3, "level", 0.5 + 0.5 * std::sin(i * 0.01)});
    std::vector<float> expected;
    for (const uint32_t size : {4096u, 512u, 37u, 1u}) {
        CAPTURE(size);
        Host host(leveled().json());
        host.activate(4096);
        const auto out = host.run(1, 4096, size, changes);
        if (expected.empty()) expected = out;
        float largest = 0;
        for (size_t i = 0; i < out.size(); ++i) largest = std::max(largest, std::fabs(out[i] - expected[i]));
        CHECK(largest < 1e-5f);
    }
}

TEST_CASE("clap state") {
    std::string saved;
    {
        Host host(leveled().json());
        host.activate();
        host.run(1, 512, 512, {{0, "level", 0.25}, {0, "mode", 0}});
        saved = host.save();
    }
    Host host(leveled().json());
    CHECK(host.load(saved));
    CHECK(host.rescans == 1);
    CHECK(host.value("level") == doctest::Approx(0.25));
    CHECK(host.value("mode") == 0);
    CHECK(host.save() == saved);
    CHECK(!host.load("broken"));
    CHECK(host.value("level") == 1);
    CHECK(host.save() == "broken");
}

TEST_CASE("clap latency changes with a restart") {
    Document d;
    d.parameters = replaceAll(choiceParam("ahead", R"("1","5")", "1"), R"("automatable":true)", R"("automatable":false)");
    d.nodes = node("n", "limiter", R"("lookahead":{"param":"ahead"},"truePeak":{"const":false})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "output_main:in");
    Host host(d.json());
    REQUIRE_MESSAGE(host.logged.empty(), host.logged);
    host.activate();
    const auto* latency = host.extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY);
    const auto before = latency->get(host.plugin);
    const int changesBefore = host.latencyChanges;
    host.run(0.1f, 2048, 512, {{10, "ahead", 1}});
    CHECK(host.restarts == 1);
    CHECK(latency->get(host.plugin) == before);
    host.deactivate();
    host.activate();
    CHECK(latency->get(host.plugin) == before + 192);  // 4 ms.
    CHECK(host.latencyChanges == changesBefore + 1);
    host.run(0.1f, 512, 512);
    CHECK(host.restarts == 1);
}

TEST_CASE("a clap plugin with a damaged graph is silent and keeps its state") {
    Host host(replaceAll(leveled().json(), R"("type":"gain")", R"("type":"unknown")"));
    REQUIRE(host.plugin);
    CHECK(host.logged.find("unknown") != std::string::npos);
    host.activate();
    CHECK(host.run(1, 512, 512).back() == 0);
    CHECK(host.load("the state of a project"));
    CHECK(host.save() == "the state of a project");
}

TEST_CASE("a clap binary without a readable graph offers no plugin") { CHECK(!Host("not json").plugin); }

TEST_CASE("clap reset") {
    Document d;
    d.nodes = node("n", "delay", R"("feedback":{"const":90})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "output_main:in");
    Host host(d.json(), true);
    host.activate();
    host.run(1, 48000, 512);
    host.plugin->reset(host.plugin);
    for (const float x : host.run(0, 48000, 512)) REQUIRE(x == 0);
}
