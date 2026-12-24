#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "clap_host.h"
#include "doctest/doctest.h"
#include "formats/clap_plugin.h"

using namespace react2ap;
using namespace react2ap::test;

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

namespace {

struct TestScreen {
    explicit TestScreen(Host& newHost) : host(newHost), calls(host.extension<ScreenExtension>(screenExtension)) {
        REQUIRE(calls->open(host.plugin, this, [](void* context, const char* text, size_t size) {
            static_cast<TestScreen*>(context)->messages.emplace_back(text, size);
        }));
        say(R"({"v":1,"t":"ready","protocol":"1.0","sdk":"1.0.0"})");
    }

    void say(const std::string& text) { calls->receive(host.plugin, text.data(), text.size()); }
    void set(const std::string& id, const std::string& value) {
        say(R"({"v":1,"t":"param.set","id":")" + id + R"(","value":)" + value + "}");
    }
    std::string last() const { return messages.empty() ? "" : messages.back(); }
    bool lastHas(const std::string& text) const { return last().find(text) != std::string::npos; }

    Host& host;
    const ScreenExtension* calls;
    std::vector<std::string> messages;
};

constexpr uint16_t beginEvent = CLAP_EVENT_PARAM_GESTURE_BEGIN, valueEvent = CLAP_EVENT_PARAM_VALUE,
                   endEvent = CLAP_EVENT_PARAM_GESTURE_END;

}  // namespace

TEST_CASE("edits on the screen reach the clap host as gestures") {
    Host host(leveled().json());
    TestScreen screen(host);
    REQUIRE(screen.lastHas(R"("t":"hello")"));
    CHECK(screen.lastHas(R"("host":{"name":"Test","version":"1","format":"clap")"));
    CHECK(screen.lastHas(R"("audio":null)"));
    const auto level = hashHostId("level");
    const std::vector<std::pair<uint16_t, clap_id>> gesture{{beginEvent, level}, {valueEvent, level}, {endEvent, level}};

    SUBCASE("while inactive") {
        screen.set("level", "-30");
        CHECK(host.flushRequests > 0);
        host.flush();
    }
    SUBCASE("while active") {
        host.activate();
        CHECK(screen.lastHas(R"("audio":{"sampleRate":48000,"maxBlockSize":512,"latency":0})"));
        screen.set("level", "-30");
        host.run(1, 512, 512);
    }
    CHECK(host.sentEvents == gesture);
    REQUIRE(host.sentValues.size() == 1);
    CHECK(host.sentValues[0] == doctest::Approx(0.5));
    CHECK(host.value("level") == doctest::Approx(0.5));
    host.flush();
    CHECK(host.sentEvents == gesture);
}

TEST_CASE("the clap host's changes reach the screen") {
    Host host(leveled().json());
    host.activate();
    TestScreen screen(host);
    host.run(1, 512, 512, {{0, "level", 0.5}});
    screen.calls->update(host.plugin, 1.0 / 60);
    CHECK(screen.lastHas(R"("t":"params","values":{"level":[-30,"-30.0 dB"]})"));
    CHECK(host.sentEvents.empty());

    const auto saved = host.save();
    screen.messages.clear();
    CHECK(host.load(saved));
    REQUIRE(screen.messages.size() == 1);
    CHECK(screen.lastHas(R"("t":"hello")"));
    CHECK(!host.load("broken"));
    CHECK(screen.lastHas("state.restoreFailed"));
}

TEST_CASE("the clap host's transport reaches the screen") {
    Host host(leveled().json());
    host.activate();
    TestScreen screen(host);
    screen.say(R"({"v":1,"t":"subscribe","topic":"transport"})");
    const auto update = [&] {
        host.run(1, 512, 512);
        screen.messages.clear();
        screen.calls->update(host.plugin, 1.0 / 60);
    };
    update();
    CHECK(screen.lastHas(R"("playing":null,"recording":null,"bpm":null)"));

    clap_event_transport_t transport{};
    transport.header = {sizeof transport, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
    transport.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE |
                      CLAP_TRANSPORT_HAS_TIME_SIGNATURE | CLAP_TRANSPORT_IS_PLAYING | CLAP_TRANSPORT_IS_LOOP_ACTIVE;
    transport.tempo = 90;
    transport.tsig_num = 6;
    transport.tsig_denom = 8;
    transport.loop_start_beats = 4 * CLAP_BEATTIME_FACTOR;
    transport.loop_end_beats = 8 * CLAP_BEATTIME_FACTOR;
    transport.song_pos_beats = 3 * CLAP_BEATTIME_FACTOR / 2;
    transport.song_pos_seconds = CLAP_SECTIME_FACTOR;
    host.transport = &transport;
    update();
    CHECK(screen.lastHas(R"("name":"transport","data":{"playing":true,"recording":false,"bpm":90,"timeSignature":[6,8],)"
                         R"("loop":{"start":4,"end":8},"beats":1.5,"seconds":1})"));

    transport.flags = CLAP_TRANSPORT_IS_LOOP_ACTIVE;
    transport.loop_end_beats = transport.loop_start_beats;
    update();
    CHECK(screen.lastHas(R"({"playing":false,"recording":false,"bpm":null,"timeSignature":null,"loop":null,"beats":null,"seconds":null})"));
}

namespace {

// The gain, and beside it MIDI that goes straight from the input to the output.
}  // namespace

TEST_CASE("MIDI passes through the clap plugin at its time") {
    Host host(midiThrough());
    const auto* ports = host.extension<clap_plugin_note_ports_t>(CLAP_EXT_NOTE_PORTS);
    for (const bool isInput : {true, false}) {
        CHECK(ports->count(host.plugin, isInput) == 1);
        clap_note_port_info_t info{};
        REQUIRE(ports->get(host.plugin, 0, isInput, &info));
        CHECK(std::string(info.name) == "keys");
        CHECK(info.preferred_dialect == CLAP_NOTE_DIALECT_MIDI);
        CHECK(!ports->get(host.plugin, 1, isInput, &info));
    }
    for (const uint32_t size : {512u, 100u, 7u}) {
        CAPTURE(size);
        host.activate();
        host.midiIn = {midiEvent(0, 0x90, 60, 100), midiEvent(300, 0x90, 64, 100), midiEvent(300, 0x80, 60, 0), midiEvent(1023, 0x80, 64, 0)};
        host.midiOut.clear();
        host.run(1, 1024, size);
        CHECK(timesAndKeys(host.midiOut) == std::vector<std::pair<uint32_t, int>>{{0, 60}, {300, 64}, {300, 60}, {1023, 64}});
        host.deactivate();
    }
}

TEST_CASE("no MIDI is lost when much comes at once") {
    Host host(midiThrough());
    host.activate();
    for (uint32_t i = 0; i < 3000; ++i) host.midiIn.push_back(midiEvent(i / 6, 0x90, static_cast<uint8_t>(i % 128), 1));
    host.run(1, 512, 512);
    CHECK(timesAndKeys(host.midiOut) == timesAndKeys(host.midiIn));
}

TEST_CASE("a clap plugin without MIDI has no note ports") {
    Host host(leveled().json());
    CHECK(!host.plugin->get_extension(host.plugin, CLAP_EXT_NOTE_PORTS));
}

TEST_CASE("the screen plays MIDI and sees it") {
    Host host(midiThrough());
    TestScreen screen(host);
    screen.say(R"({"v":1,"t":"midi.send","events":[[0,144,50,100]]})");  // Without audio nothing plays it.
    host.activate();
    screen.say(R"({"v":1,"t":"subscribe","topic":"midi"})");
    screen.say(R"({"v":1,"t":"midi.send","events":[[0,144,60,100],[0.0125,128,60,0]]})");  // 600 samples apart.
    host.midiIn = {midiEvent(120, 0x90, 72, 90)};
    host.run(1, 1024, 256);
    CHECK(timesAndKeys(host.midiOut) == std::vector<std::pair<uint32_t, int>>{{0, 60}, {120, 72}, {600, 60}});
    screen.messages.clear();
    screen.calls->update(host.plugin, 0.02);
    CHECK(screen.lastHas(R"("name":"midi","data":{"events":[[0,144,60,100],[0.0025,144,72,90],[0.0125,128,60,0]]})"));

    host.midiIn.clear();
    for (uint32_t i = 0; i < 300; ++i) host.midiIn.push_back(midiEvent(i, 0x90, static_cast<uint8_t>(i % 128), 1));
    host.run(1, 512, 512);
    screen.messages.clear();
    screen.calls->update(host.plugin, 0.02);
    CHECK(screen.lastHas(R"("events":[[0,144,44,1],)"));  // The newest 256.
}

TEST_CASE("closing the screen ends its edits") {
    Host host(leveled().json());
    const auto level = hashHostId("level");
    TestScreen screen(host);
    screen.say(R"({"v":1,"t":"param.begin","id":"level"})");
    screen.calls->close(host.plugin);
    host.flush();
    CHECK(host.sentEvents == std::vector<std::pair<uint16_t, clap_id>>{{beginEvent, level}, {endEvent, level}});
    const auto count = screen.messages.size();
    screen.set("level", "-30");
    screen.calls->update(host.plugin, 1);
    CHECK(screen.messages.size() == count);
    CHECK(host.value("level") == 1);

    // The host may destroy the plugin with an edit still open.
    TestScreen another(host);
    another.say(R"({"v":1,"t":"param.begin","id":"level"})");
}

TEST_CASE("no edit is lost when the clap host takes few events") {
    Host host(leveled().json());
    TestScreen screen(host);
    constexpr size_t edits = 1000;  // Three events each, more than the queue holds.
    for (size_t i = 0; i < edits; ++i) screen.set("level", std::to_string(-static_cast<int>(i % 60)));
    for (int i = 0; i < 100 && host.sentEvents.size() < 3 * edits; ++i) {
        host.room = 100;
        host.callbackRequests = host.flushRequests = 0;
        host.flush();
        if (host.sentEvents.size() == 3 * edits) break;
        REQUIRE(host.callbackRequests > 0);
        host.plugin->on_main_thread(host.plugin);
        REQUIRE(host.flushRequests > 0);
    }
    REQUIRE(host.sentEvents.size() == 3 * edits);
    REQUIRE(host.sentValues.size() == edits);
    for (size_t i = 0; i < edits; ++i) {
        REQUIRE(host.sentEvents[3 * i].first == beginEvent);
        REQUIRE(host.sentEvents[3 * i + 2].first == endEvent);
        REQUIRE(host.sentValues[i] == doctest::Approx(1 - static_cast<double>(i % 60) / 60));
    }
}

TEST_CASE("the clap host learns that saved screen data has changed") {
    Host host(leveled().json());
    TestScreen screen(host);
    screen.say(R"({"v":1,"t":"ui.set","data":{"tab":"eq"}})");
    CHECK(host.dirty == 1);
    CHECK(host.save().find("tab") != std::string::npos);
}

TEST_CASE("the clap host learns of a loaded preset") {
    // Keeps the test out of the user's own presets.
    struct Home {
        explicit Home(const std::string& path) { setVariable(homeVariable, path); }
        ~Home() { setVariable(homeVariable, before); }
        std::string before = std::getenv(homeVariable) ? std::getenv(homeVariable) : "";
    };
    const Home home((fs::temp_directory_path() / "react2ap-clap-home").string());
    Host host(leveled().json());
    TestScreen screen(host);
    const auto ask = [&](const std::string& method, const std::string& args) {
        screen.messages.clear();
        screen.say(R"({"v":1,"t":"call","req":1,"method":")" + method + R"(","args":{)" + args + "}}");
        for (int i = 0; i < 10000 && screen.messages.empty(); ++i) {
            if (host.callbackRequests.exchange(0) > 0) host.plugin->on_main_thread(host.plugin);
            if (screen.messages.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK_MESSAGE(screen.lastHas(R"("t":"result")"), screen.last());
    };
    screen.set("level", "-30");
    ask("preset.save", R"("name":"Quiet")");
    screen.set("level", "0");
    host.rescans = host.dirty = 0;
    ask("preset.load", R"("id":"user:Quiet")");
    CHECK(host.value("level") == doctest::Approx(0.5));
    CHECK(host.rescans == 1);
    CHECK(host.dirty == 1);
    ask("preset.delete", R"("id":"user:Quiet")");
    fs::remove_all(fs::temp_directory_path() / "react2ap-clap-home");
}

TEST_CASE("a clap plugin with a damaged graph opens no screen") {
    Host host(replaceAll(leveled().json(), R"("type":"gain")", R"("type":"unknown")"));
    const auto* calls = host.extension<ScreenExtension>(screenExtension);
    CHECK(!calls->open(host.plugin, nullptr, [](void*, const char*, size_t) {}));
    calls->update(host.plugin, 1);
    calls->close(host.plugin);
}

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
