#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "apps/devhost/app_memory.h"
#include "apps/devhost/folder_watch.h"
#include "apps/devhost/host.h"
#include "apps/devhost/piano.h"
#include "clap_host.h"
#include "doctest/doctest.h"
#include "formats/clap_plugin.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

struct Setup {
    Setup() : host([](ScreenSize) { return true; }) {
        fs::create_directories(folder);
        host.setSampleRate(48000);
        host.update();
    }
    ~Setup() {
        std::error_code error;
        fs::remove_all(folder, error);
    }

    std::vector<GraphError> load(const std::string& json) {
        std::ofstream(folder / "graph.json", std::ios::binary) << json;
        return host.load(folder);
    }

    // The peak of the left channel over the last buffer.
    float play(int buffers = 40, float input = 0, std::vector<MidiBytes> midi = {}) {
        constexpr uint32_t frames = 1100;  // Longer than what the plugin takes at once.
        std::vector<float> in(frames, input), left(frames), right(frames);
        for (int i = 0; i < buffers; ++i) {
            host.update();
            std::fill(left.begin(), left.end(), 9.0f);
            host.process({in.data(), nullptr}, {left.data(), right.data()}, frames, midi);
            midi.clear();
        }
        float peak = 0;
        for (const float x : left) peak = std::max(peak, std::abs(x));
        return peak;
    }

    const ScreenExtension& screen() const {
        return *static_cast<const ScreenExtension*>(host.plugin()->get_extension(host.plugin(), screenExtension));
    }
    // Connects a screen, which collects the messages in `received`.
    void openScreen() {
        REQUIRE(screen().open(host.plugin(), &received, [](void* context, const char* text, size_t size) {
            static_cast<std::string*>(context)->append(text, size).append("\n");
        }));
        say(R"({"v":1,"t":"ready","protocol":"1.0","sdk":"1.0.0"})");
    }
    void say(const std::string& text) { screen().receive(host.plugin(), text.data(), text.size()); }

    double value(const std::string& id) const {
        double result = -1;
        const auto* params = static_cast<const clap_plugin_params_t*>(host.plugin()->get_extension(host.plugin(), CLAP_EXT_PARAMS));
        CHECK(params->get_value(host.plugin(), hashHostId(id), &result));
        return result;
    }

    fs::path folder = fs::temp_directory_path() / ("react2ap-devhost-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::string received;
    DevHost host;
};

}  // namespace

TEST_CASE("the development host plays its signals through the plugin") {
    Setup s;
    CHECK(s.play() == 0);  // Nothing is loaded yet.
    REQUIRE(s.load(leveled().json()).empty());
    CHECK(s.play() == 0);

    s.host.setSignal(Signal::sine);
    CHECK(s.play() == doctest::Approx(0.25).epsilon(0.01));
    s.host.setSignal(Signal::noise);
    CHECK(s.play() == doctest::Approx(0.25).epsilon(0.05));
    s.host.setSignal(Signal::device);
    CHECK(s.play(40, 0.5f) == doctest::Approx(0.5).epsilon(0.001));
    CHECK(s.play(40, 5) == 1);  // Protects the ears.
    s.host.setSignal(Signal::silence);
    CHECK(s.play(40, 0.5f) == 0);
}

TEST_CASE("the development host repeats a sound file") {
    Setup s;
    REQUIRE(s.load(leveled().json()).empty());
    std::string problem;
    CHECK(!s.host.setFile(s.folder / "missing.wav", problem));
    CHECK(problem.find("missing.wav") != std::string::npos);

    // 16-bit mono at another rate than the device's, 0.01 s long.
    constexpr uint32_t frames = 441, rate = 44100;
    std::string wav = "RIFF";
    const auto number = [&](uint32_t x, int bytes) {
        for (int i = 0; i < bytes; ++i) wav += static_cast<char>(x >> (8 * i));
    };
    number(36 + frames * 2, 4);
    wav += "WAVEfmt ";
    number(16, 4), number(1, 2), number(1, 2), number(rate, 4), number(rate * 2, 4), number(2, 2), number(16, 2);
    wav += "data";
    number(frames * 2, 4);
    for (uint32_t i = 0; i < frames; ++i) number(16384, 2);
    std::ofstream(s.folder / "sound.wav", std::ios::binary) << wav;
    REQUIRE(s.host.setFile(s.folder / "sound.wav", problem));
    CHECK(s.play() > 0.45f);  // Long after its end.
}

TEST_CASE("the development host takes over a new version of the plugin") {
    Setup s;
    REQUIRE(s.load(leveled().json()).empty());
    s.host.setSignal(Signal::device);
    s.openScreen();
    CHECK(s.received.find(R"("format":"devhost")") != std::string::npos);
    s.say(R"({"v":1,"t":"param.set","id":"level","value":-20})");
    CHECK(s.play(40, 1) == doctest::Approx(0.1).epsilon(0.01));
    const double level = s.value("level");

    // Another parameter is added.
    auto next = leveled();
    next.parameters += "," + floatParam("more", "dB", "-60", "0");
    REQUIRE(s.load(next.json()).empty());
    CHECK(s.value("level") == doctest::Approx(level));
    CHECK(s.value("more") == 1);
    CHECK(s.play(40, 1) == doctest::Approx(0.1).epsilon(0.01));

    // One that cannot be used changes nothing.
    const auto* before = s.host.plugin();
    const auto errors = s.load("{");
    REQUIRE(!errors.empty());
    CHECK(s.host.plugin() == before);
    CHECK(s.play(40, 1) == doctest::Approx(0.1).epsilon(0.01));

    // Another plugin starts with its own values.
    REQUIRE(s.load(replaceAll(leveled().json(), "com.vendor.myfilter", "com.vendor.other")).empty());
    CHECK(s.value("level") == 1);
}

TEST_CASE("the development host has a transport and follows the device") {
    Setup s;
    REQUIRE(s.load(leveled().json()).empty());
    s.openScreen();
    s.say(R"({"v":1,"t":"subscribe","topic":"transport"})");
    s.host.setTempo(90);
    s.host.setPlaying(true);
    s.play();
    s.screen().update(s.host.plugin(), 1);
    CAPTURE(s.received);
    CHECK(s.received.find(R"("bpm":90)") != std::string::npos);
    CHECK(s.received.find(R"("playing":true)") != std::string::npos);

    s.host.setSignal(Signal::sine);
    s.host.setSampleRate(96000);
    std::array<float, 64> out{};
    s.host.process({}, {out.data(), nullptr}, 64, {});
    CHECK(std::all_of(out.begin(), out.end(), [](float x) { return x == 0; }));  // Not prepared for the rate yet.
    CHECK(s.play() == doctest::Approx(0.25).epsilon(0.01));
}

TEST_CASE("the development host plays MIDI") {
    Setup s;
    REQUIRE(s.load(leveled().json()).empty());
    CHECK(!s.host.takesMidi());
    s.play(1, 0, {{0x90, 60, 100}});  // Has nowhere to go.

    REQUIRE(s.load(midiThrough()).empty());
    CHECK(s.host.takesMidi());
    s.openScreen();
    s.say(R"({"v":1,"t":"subscribe","topic":"midi"})");
    s.received.clear();
    s.play(1, 0, {{0x90, 61, 100}});
    s.screen().update(s.host.plugin(), 1);
    CAPTURE(s.received);
    CHECK(s.received.find("61") != std::string::npos);
}

TEST_CASE("an app keeps the state and the settings of its plugin") {
    Setup s;
    REQUIRE(s.load(leveled().json()).empty());
    s.openScreen();
    s.say(R"({"v":1,"t":"param.set","id":"level","value":-20})");
    s.play(1);
    const double level = s.value("level");
    CHECK(level != 1);

    const AppMemory memory(s.folder / "new" / "memory");
    CHECK(memory.settings() == AppSettings{});
    CHECK(!memory.state());
    const AppSettings settings{Signal::device, 97.5, true};
    REQUIRE(memory.save(settings, s.host.state()));
    CHECK(memory.settings() == settings);

    DevHost next([](ScreenSize) { return true; }, "standalone");
    REQUIRE(next.load(s.folder).empty());
    const auto state = memory.state();
    REQUIRE(state);
    CHECK(next.setState(*state));
    CHECK(next.state() == *state);
    CHECK(!next.setState(std::as_bytes(std::span("nonsense"))));

    // A file is not kept, and without a state the one before stays.
    REQUIRE(memory.save({Signal::file, 120, false}, {}));
    CHECK(memory.settings() == AppSettings{});
    CHECK(memory.state() == state);

    for (const auto* text : {"", "[]", "{", R"({"signal":1,"tempo":"fast","keyboard":[]})", R"({"signal":"other"})"}) {
        CAPTURE(text);
        std::ofstream(s.folder / "new" / "memory" / "settings.json", std::ios::binary) << text;
        CHECK(memory.settings() == AppSettings{});
    }
    std::ofstream(s.folder / "new" / "memory" / "settings.json", std::ios::binary) << R"({"tempo":5000})";
    CHECK(memory.settings().tempo == 999);

    const AppMemory nowhere{fs::path()};
    CHECK(nowhere.settings() == AppSettings{});
    CHECK(!nowhere.state());
    CHECK(!nowhere.save(settings, {}));
}

TEST_CASE("the keys of the computer play notes") {
    Piano::Codes codes{};
    for (size_t i = 0; i < codes.size(); ++i) codes[i] = 100 + static_cast<int>(i);
    std::vector<MidiBytes> played;
    Piano piano(codes, [&](const MidiBytes& message) { played.push_back(message); });
    constexpr int c = 100, e = 104, highE = 116, down = 117, up = 118;

    CHECK(!piano.press(99));
    CHECK(!piano.release(c));
    CHECK(piano.press(c));
    CHECK(piano.press(c));  // Repeats.
    CHECK(played == std::vector<MidiBytes>{{0x90, 60, 100}});
    // The note ends that has begun, also in another octave.
    CHECK(piano.press(up));
    CHECK(piano.press(e));
    CHECK(piano.release(c));
    CHECK(played.back() == MidiBytes{0x80, 60, 0});
    piano.releaseAll();
    CHECK(played.back() == MidiBytes{0x80, 76, 0});
    CHECK(!piano.release(e));

    for (int i = 0; i < 20; ++i) piano.press(down);
    piano.press(c);
    CHECK(played.back() == MidiBytes{0x90, 0, 100});
    for (int i = 0; i < 20; ++i) piano.press(up);
    piano.press(highE);
    CHECK(played.back() == MidiBytes{0x90, 124, 100});
}

TEST_CASE("the development host waits until files are written") {
    const auto folder = fs::temp_directory_path() / "react2ap-watch";
    fs::create_directories(folder / "ui");
    const auto write = [&](const char* name, const std::string& text) { std::ofstream(folder / name, std::ios::binary) << text; };
    write("graph.json", "1");
    FolderWatch watch(folder);
    CHECK(!watch.hasChanged());
    write("graph.json", "12");
    CHECK(!watch.hasChanged());
    write("ui/app.js", "1");
    CHECK(!watch.hasChanged());  // Still being written.
    CHECK(watch.hasChanged());
    CHECK(!watch.hasChanged());
    fs::remove(folder / "ui" / "app.js");
    CHECK(!watch.hasChanged());
    CHECK(watch.hasChanged());
    fs::remove_all(folder);
}
