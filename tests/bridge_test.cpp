#include "bridge/bridge.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "engine/parameter_text.h"
#include "platform/files.h"
#include "rendering.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

using choc::value::Value;

Value parsed(const std::string& text) {
    std::string problem;
    auto value = parseJson(text, problem);
    REQUIRE_MESSAGE(value, problem << " in " << text);
    return std::move(*value);
}

std::string textOf(const choc::value::ValueView& value) { return std::string(value.getString()); }

Document screenDocument() {
    auto d = chain("meter", "", floatParam("level", "dB", "-60", "0") + "," + boolParam("solo", false) + "," +
                                    choiceParam("mode", R"("soft","warm")", "warm"));
    d.nodes += "," + node("g", "gain", R"("db":{"param":"level"})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "g:in") + "," + edge("g:out", "output_main:in");
    d.resources = R"({"id":"room","kind":"impulse","default":null,"userSelectable":true},)"
                  R"({"id":"fixed","kind":"impulse","default":null,"userSelectable":false})";
    d.streams = R"({"id":"s","node":"n","kind":"meter"})";
    return d;
}

struct TestDialog final : FileDialog {
    explicit TestDialog(int& newCount) : count(newCount) { ++count; }
    ~TestDialog() override { --count; }
    int& count;
};

// Holds the presets, and is gone after the test.
struct PresetFolder {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() / ("react2ap-bridge-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    ~PresetFolder() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

// Plays the part of the page and of the host.
struct Screen {
    std::unique_ptr<Engine> engine = makeEngine(screenDocument());
    Session session{*engine, "."};
    PresetFolder folder;
    Presets presets{folder.path / "factory", folder.path / "user"};
    std::vector<std::string> sent;
    std::string edits;  // What the host was told.
    ScreenSize asked;                   // For the window.
    std::optional<ScreenSize> granted;  // Empty when the host refuses.
    int dialogs = 0;            // Open now.
    FileDialog::Done choose;    // Ends the last dialog.
    Transport transport;        // Of the host.
    std::vector<TimedMidi> played, received;  // To the engine, and what came into it.
    bool hasMidiRoom = true;
    std::optional<Bridge> bridge;

    explicit Screen(const std::string& format = "clap") {
        bridge.emplace(*engine, session, presets, HostInfo{"Test", {}, format, false},
                       BridgeCallbacks{[this](const std::string& text) { sent.push_back(text); },
                                       [this](size_t i) { edits += "begin" + std::to_string(i) + " "; },
                                       [this](size_t i, double) { edits += "set" + std::to_string(i) + " "; },
                                       [this](size_t i) { edits += "end" + std::to_string(i) + " "; },
                                       [this] { edits += "state "; },
                                       [this](ScreenSize wanted) -> std::optional<ScreenSize> {
                                           asked = wanted;
                                           return granted;
                                       },
                                       [this](FileDialog::Done done) {
                                           choose = std::move(done);
                                           return std::make_unique<TestDialog>(dialogs);
                                       },
                                       [this] { edits += "preset "; }, [this] { return transport; },
                                       [this](const std::vector<TimedMidi>& events) {
                                           if (hasMidiRoom) played = events;
                                           return hasMidiRoom;
                                       },
                                       [this] { return std::exchange(received, {}); }});
    }

    void connect() {
        say(R"("t":"ready","protocol":"1.0","sdk":"0.1.0")");
        CHECK(textOf(only()["t"]) == "hello");
    }

    void say(const std::string& fields) { bridge->receive(R"({"v":1,)" + fields + "}"); }

    void update() { bridge->update(1.0 / Bridge::frameRate); }

    // Until the files have been used and the screen has its answer.
    void await() {
        for (int i = 0; i < 10000 && sent.empty(); ++i) {
            presets.update();
            if (sent.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    // The one message since the last call.
    Value only() {
        REQUIRE(sent.size() == 1);
        auto message = parsed(sent[0]);
        sent.clear();
        return message;
    }

    // The code of the error, with the call's number behind it.
    std::string error() {
        const auto message = only();
        REQUIRE(textOf(message["t"]) == "error");
        return textOf(message["code"]) +
               (message.hasObjectMember("req") ? " " + std::to_string(message["req"].getWithDefault<int64_t>(0)) : "");
    }

    std::string takeEdits() { return std::exchange(edits, {}); }

    void play() { run(*engine, constant(2048, 0.5f, 0.5f), 512); }
};

std::string call(int req, const std::string& method, const std::string& args) {
    return R"("t":"call","req":)" + std::to_string(req) + R"(,"method":")" + method + R"(","args":{)" + args + "}";
}

}  // namespace

TEST_CASE("the parser agrees with the contract's example messages") {
    std::ifstream file(REACT2AP_CONTRACTS_DIR "/fixtures/bridge-messages.json", std::ios::binary);
    REQUIRE(file.good());
    std::stringstream text;
    text << file.rdbuf();
    const auto examples = parsed(text.str());
    REQUIRE(examples.size() > 0);
    for (uint32_t i = 0; i < examples.size(); ++i) {
        const auto example = examples[i];
        const auto message = choc::json::toString(example["message"]);
        CAPTURE(message);
        const auto result = parseMessage(message);
        const auto* error = std::get_if<MessageError>(&result);
        CHECK((error ? error->code : "") == (example["code"].isString() ? textOf(example["code"]) : ""));
    }
}

TEST_CASE("the screen asks for the size of its window") {
    Screen screen;
    screen.connect();
    screen.granted = {{800, 500}};
    screen.say(call(1, "ui.resize", R"("width":900.4,"height":500)"));
    CHECK(screen.asked == ScreenSize{900, 500});
    const auto answer = screen.only();
    CHECK(textOf(answer["t"]) == "result");
    CHECK(answer["value"]["width"].getWithDefault<int64_t>(0) == 800);
    CHECK(answer["value"]["height"].getWithDefault<int64_t>(0) == 500);

    screen.asked = {};
    for (const auto* args : {R"("width":900)", R"("width":0,"height":500)", R"("width":-1,"height":500)",
                             R"("width":"900","height":500)", R"("width":900,"height":500,"depth":1)"}) {
        CAPTURE(args);
        screen.say(call(2, "ui.resize", args));
        CHECK(screen.error() == "E_BAD_ARGS 2");
    }
    CHECK(screen.asked == ScreenSize{});

    screen.granted.reset();
    screen.say(call(3, "ui.resize", R"("width":1e300,"height":0.1)"));
    CHECK(screen.asked == ScreenSize{65535, 1});
    CHECK(screen.error() == "E_HOST_REFUSED 3");
}

TEST_CASE("messages that are too large or no JSON are refused") {
    Screen screen;
    screen.connect();
    screen.bridge->receive("{");
    CHECK(screen.error() == "E_MALFORMED");
    screen.bridge->receive(std::string(maxMessageSize + 1, ' '));
    CHECK(screen.error() == "E_TOO_LARGE");
    screen.say(R"("t":"ui.set","data":{"a":")" + std::string(maxUiSize, 'x') + "\"}");
    CHECK(screen.error() == "E_TOO_LARGE");
    // The number of the call comes back even when the rest cannot be used.
    screen.say(R"("t":"call","req":4,"method":"param.format")");
    CHECK(screen.error() == "E_MALFORMED 4");
}

TEST_CASE("a connection starts with ready and hello") {
    Screen screen;
    screen.say(R"("t":"param.set","id":"level","value":-6)");
    screen.say(R"("t":"nonsense")");
    screen.update();
    CHECK(screen.sent.empty());
    CHECK(screen.engine->parameters().get(0) == 0);

    screen.say(R"("t":"ready","protocol":"1.4","sdk":"0.1.0")");
    auto hello = screen.only();
    CHECK(textOf(hello["protocol"]) == protocolVersion);
    CHECK(textOf(hello["plugin"]["id"]) == "com.vendor.myfilter");
    CHECK(textOf(hello["host"]["name"]) == "Test");
    CHECK(hello["host"]["version"].isVoid());
    CHECK(hello["audio"].isVoid());
    CHECK(hello["ui"].size() == 0);
    REQUIRE(hello["parameters"].size() == 3);
    CHECK(textOf(hello["parameters"][0]["id"]) == "level");
    CHECK(!hello["parameters"][0].hasObjectMember("hostId"));
    CHECK(!hello["parameters"][1].hasObjectMember("min"));
    CHECK(hello["parameters"][1]["value"].isBool());
    CHECK(textOf(hello["parameters"][2]["value"]) == "warm");
    CHECK(textOf(hello["streams"][0]["id"]) == "s");
    CHECK(textOf(hello["resources"][0]["status"]) == "empty");

    // The audio settings make a new hello, a new latency alone an event.
    screen.bridge->setAudio({48000, 512, 0});
    CHECK(screen.only()["audio"]["maxBlockSize"].getWithDefault<int64_t>(0) == 512);
    screen.bridge->setAudio({48000, 512, 0});
    CHECK(screen.sent.empty());
    screen.bridge->setAudio({48000, 512, 64});
    const auto event = screen.only();
    CHECK(textOf(event["name"]) == "latency");
    CHECK(event["data"]["samples"].getWithDefault<int64_t>(0) == 64);
}

TEST_CASE("another protocol ends the connection") {
    Screen screen;
    screen.say(R"("t":"ready","protocol":"2.0","sdk":"2.0.0")");
    CHECK(screen.error() == "E_PROTOCOL");
    screen.connect();
    screen.say(R"("t":"param.begin","id":"level")");
    screen.say(R"("t":"ready","protocol":"2.0","sdk":"2.0.0")");
    CHECK(screen.error() == "E_PROTOCOL");
    CHECK(screen.takeEdits() == "begin0 end0 ");
    screen.say(R"("t":"nonsense")");
    CHECK(screen.sent.empty());
}

TEST_CASE("edits reach the host as gestures") {
    Screen screen;
    screen.connect();
    screen.say(R"("t":"param.set","id":"level","value":-6)");
    CHECK(screen.takeEdits() == "begin0 set0 end0 ");
    screen.say(R"("t":"param.begin","id":"level")");
    screen.say(R"("t":"param.begin","id":"level")");
    screen.say(R"("t":"param.set","id":"level","value":-7)");
    screen.say(R"("t":"param.set","id":"level","value":-100)");
    screen.say(R"("t":"param.end","id":"level")");
    screen.say(R"("t":"param.end","id":"level")");
    CHECK(screen.takeEdits() == "begin0 set0 set0 end0 ");
    CHECK(screen.engine->parameters().get(0) == -60);

    // The host does not record parameters that cannot be automated.
    screen.say(R"("t":"param.set","id":"solo","value":true)");
    CHECK(screen.takeEdits() == "set1 ");
    CHECK(screen.engine->parameters().get(1) == 1);
    CHECK(screen.sent.empty());

    screen.say(R"("t":"param.set","id":"other","value":1)");
    CHECK(screen.error() == "E_UNKNOWN_PARAM");
    screen.say(R"("t":"param.set","id":"solo","value":1)");
    CHECK(screen.error() == "E_UNKNOWN_PARAM");
    screen.say(R"("t":"param.set","id":"mode","value":"loud")");
    CHECK(screen.error() == "E_UNKNOWN_PARAM");
    CHECK(screen.takeEdits().empty());

    // An open edit ends with the connection.
    screen.say(R"("t":"param.begin","id":"mode")");
    screen.connect();
    CHECK(screen.takeEdits() == "begin2 end2 ");
    screen.say(R"("t":"param.begin","id":"mode")");
    screen.bridge.reset();
    CHECK(screen.takeEdits() == "begin2 end2 ");
}

TEST_CASE("changed parameters are sent once each frame") {
    Screen screen;
    screen.connect();
    screen.update();
    CHECK(screen.sent.empty());

    screen.engine->parameters().set(0, -3);
    screen.engine->parameters().set(2, 0);
    screen.update();
    auto values = screen.only();
    CHECK(values["values"].size() == 2);
    CHECK(values["values"]["level"][0].getWithDefault<double>(0) == -3);
    CHECK(textOf(values["values"]["mode"][0]) == "soft");
    screen.update();
    CHECK(screen.sent.empty());

    // A value that was cut to what it already was still has to move the knob back.
    screen.engine->parameters().set(0, 0);
    screen.update();
    screen.sent.clear();
    screen.say(R"("t":"param.set","id":"level","value":50)");
    screen.update();
    CHECK(screen.only()["values"]["level"][0].getWithDefault<double>(1) == 0);

    // While the user holds the knob, the host does not move it.
    screen.say(R"("t":"param.begin","id":"level")");
    screen.engine->parameters().set(0, -20);
    screen.update();
    CHECK(screen.sent.empty());
    screen.say(R"("t":"param.set","id":"level","value":-10)");
    screen.engine->parameters().set(0, -30);
    screen.update();
    CHECK(screen.only()["values"]["level"][0].getWithDefault<double>(0) == -10);
    screen.say(R"("t":"param.end","id":"level")");
    screen.update();
    CHECK(screen.only()["values"]["level"][0].getWithDefault<double>(0) == -30);
}

TEST_CASE("frames wait for a slow screen") {
    Screen screen;
    screen.engine->activate(48000, 512);
    screen.connect();
    const auto frame = [&]() -> int64_t {
        screen.play();
        screen.update();
        if (screen.sent.empty()) return 0;
        const auto message = screen.only();
        CHECK(textOf(message["t"]) == "frame");
        CHECK(message["data"]["s"]["peak"].size() == 2);
        return message["seq"].getWithDefault<int64_t>(0);
    };
    CHECK(frame() == 0);
    screen.say(R"("t":"subscribe","topic":"stream:other")");
    CHECK(screen.error() == "E_UNKNOWN_STREAM");
    screen.say(R"("t":"subscribe","topic":"stream:s")");
    screen.say(R"("t":"subscribe","topic":"stream:s")");
    CHECK(frame() == 1);
    CHECK(frame() == 2);
    CHECK(frame() == 0);
    screen.say(R"("t":"frame.ack","seq":9)");  // Never sent.
    CHECK(frame() == 0);
    screen.say(R"("t":"frame.ack","seq":1)");
    CHECK(frame() == 3);
    CHECK(frame() == 0);
    screen.say(R"("t":"frame.ack","seq":3)");

    screen.say(R"("t":"ui.visible","visible":false)");
    CHECK(frame() == 0);
    screen.say(R"("t":"ui.visible","visible":true)");
    CHECK(frame() == 4);
    screen.say(R"("t":"unsubscribe","topic":"stream:s")");
    CHECK(frame() == 0);

    // A new page starts from nothing.
    screen.say(R"("t":"subscribe","topic":"stream:s")");
    screen.connect();
    CHECK(frame() == 0);
    screen.say(R"("t":"subscribe","topic":"stream:s")");
    CHECK(frame() == 1);
}

TEST_CASE("calls are answered with their number") {
    Screen screen;
    screen.connect();
    const auto result = [&](int req) {
        const auto message = screen.only();
        REQUIRE(textOf(message["t"]) == "result");
        CHECK(message["req"].getWithDefault<int64_t>(0) == req);
        return choc::json::toString(message["value"]);
    };
    const auto& level = screen.engine->graph().parameters[0];
    screen.say(call(1, "param.format", R"("id":"level","value":-3)"));
    CHECK(result(1) == jsonString(valueToText(level, -3)));
    screen.say(call(2, "param.parse", R"("id":"mode","text":"soft")"));
    CHECK(result(2) == R"("soft")");
    screen.say(call(3, "param.parse", R"("id":"level","text":"loud")"));
    CHECK(screen.error() == "E_BAD_ARGS 3");
    screen.say(call(4, "param.format", R"("id":"level")"));
    CHECK(screen.error() == "E_BAD_ARGS 4");
    screen.say(call(5, "param.format", R"("id":"level","value":1,"more":1)"));
    CHECK(screen.error() == "E_BAD_ARGS 5");
    screen.say(call(6, "param.format", R"("id":"other","value":1)"));
    CHECK(screen.error() == "E_UNKNOWN_PARAM 6");
    screen.say(call(7, "file.read", ""));
    CHECK(screen.error() == "E_UNKNOWN_METHOD 7");
    screen.say(call(8, "resource.reset", R"("id":"fixed")"));
    CHECK(screen.error() == "E_UNKNOWN_RESOURCE 8");
    screen.say(call(9, "resource.reset", R"("id":"room")"));
    CHECK(parsed(result(9))["status"].getString() == "empty");
    CHECK(screen.takeEdits() == "state ");
}

TEST_CASE("the user chooses the file of a resource") {
    namespace fs = std::filesystem;
    struct File {
        ~File() { fs::remove(path); }
        const fs::path path = fs::temp_directory_path() / "react2ap-bridge-test.wav";
    } file;
    std::ofstream(file.path) << "only some text";

    Screen screen;
    screen.connect();
    const auto ask = [&](int req) { screen.say(call(req, "resource.choose", R"("id":"room")")); };
    screen.say(call(1, "resource.choose", R"("id":"fixed")"));
    CHECK(screen.error() == "E_UNKNOWN_RESOURCE 1");
    screen.say(call(2, "resource.choose", R"("id":"room","path":"/secret")"));
    CHECK(screen.error() == "E_BAD_ARGS 2");
    CHECK(screen.dialogs == 0);

    // Only one at a time, and other calls are answered meanwhile.
    ask(3);
    CHECK(screen.dialogs == 1);
    CHECK(screen.sent.empty());
    ask(4);
    CHECK(screen.error() == "E_BUSY 4");
    screen.say(call(5, "param.parse", R"("id":"mode","text":"soft")"));
    CHECK(screen.only()["req"].getWithDefault<int64_t>(0) == 5);
    screen.choose({});
    CHECK(screen.dialogs == 0);
    auto answer = screen.only();
    CHECK(answer["req"].getWithDefault<int64_t>(0) == 3);
    CHECK(answer["value"].isVoid());

    ask(6);
    screen.choose(file.path.parent_path() / "react2ap-gone.wav");
    CHECK(screen.error() == "E_IO 6");
    ask(7);
    screen.choose(file.path.parent_path());
    CHECK(screen.error() == "E_IO 7");

    ask(8);
    screen.choose(file.path);
    CHECK(screen.sent.at(0).find(file.path.parent_path().string()) == std::string::npos);
    answer = screen.only();
    CHECK(answer["req"].getWithDefault<int64_t>(0) == 8);
    CHECK(textOf(answer["value"]["status"]) == "loading");
    screen.session.finishLoading();
    screen.update();
    answer = screen.only();
    CHECK(textOf(answer["name"]) == "resource");
    CHECK(textOf(answer["data"]["status"]) == "failed");
    CHECK(textOf(answer["data"]["name"]) == "react2ap-bridge-test.wav");

    // The dialog goes with the page that asked for it.
    ask(9);
    screen.connect();
    CHECK(screen.dialogs == 0);
    ask(10);
    CHECK(screen.dialogs == 1);
    screen.bridge.reset();
    CHECK(screen.dialogs == 0);
}

TEST_CASE("an auv3 takes only files that fit into its state") {
    namespace fs = std::filesystem;
    struct File {
        ~File() { fs::remove(path); }
        const fs::path path = fs::temp_directory_path() / "react2ap-bridge-large.wav";
    } file;
    std::ofstream(file.path) << "x";
    fs::resize_file(file.path, maxEmbeddedFile + 1);
    for (const auto* format : {"auv3", "clap"}) {
        CAPTURE(format);
        Screen screen(format);
        screen.connect();
        screen.say(call(1, "resource.choose", R"("id":"room")"));
        screen.choose(file.path);
        if (std::string(format) == "auv3") CHECK(screen.error() == "E_RESOURCE_TOO_LARGE 1");
        else CHECK(textOf(screen.only()["value"]["status"]) == "loading");
    }
}

TEST_CASE("presets are saved, listed, loaded and deleted") {
    namespace fs = std::filesystem;
    Screen screen;
    screen.connect();
    int req = 0;
    const auto ask = [&](const std::string& method, const std::string& args) {
        screen.say(call(++req, method, args));
        screen.await();
    };
    const auto result = [&] {
        const auto message = screen.only();
        REQUIRE(textOf(message["t"]) == "result");
        CHECK(message["req"].getWithDefault<int64_t>(0) == req);
        return choc::json::toString(message["value"]);
    };
    const auto error = [&] {
        const auto text = screen.error();
        CHECK(text.ends_with(" " + std::to_string(req)));
        return text.substr(0, text.find(' '));
    };
    const auto json = [](const std::string& text) { return choc::json::toString(parsed(text)); };
    const std::string warm = R"({"id":"user:Warm","name":"Warm","source":"user"})";

    ask("preset.list", "");
    CHECK(result() == "[]");
    screen.engine->parameters().set(0, -6);
    screen.say(R"("t":"ui.set","data":{"tab":"eq"})");
    ask("preset.save", R"("name":"Warm")");
    CHECK(result() == json(warm));
    const auto file = screen.folder.path / "user" / "Warm.r2preset";
    REQUIRE(fs::is_regular_file(file));
    fs::create_directories(screen.folder.path / "factory");
    fs::copy_file(file, screen.folder.path / "factory" / "Init.r2preset");
    ask("preset.list", "");
    CHECK(result() == json(R"([{"id":"factory:Init","name":"Init","source":"factory"},)" + warm + "]"));

    screen.engine->parameters().set(0, -30);
    screen.say(R"("t":"ui.set","data":{"tab":"later"})");
    screen.takeEdits();
    SUBCASE("loading keeps the screen's part") {
        for (const std::string id : {"user:Warm", "factory:Init"}) {
            screen.engine->parameters().set(0, -30);
            ask("preset.load", R"("id":")" + id + "\"");
            CHECK(screen.takeEdits() == "preset ");
            REQUIRE(screen.sent.size() == 2);
            const auto hello = parsed(screen.sent[0]);
            CHECK(textOf(hello["t"]) == "hello");
            CHECK(textOf(hello["ui"]["tab"]) == "later");
            CHECK(screen.engine->parameters().get(0) == -6);
            screen.sent.erase(screen.sent.begin());
            CHECK(result() == "null");
        }
    }
    SUBCASE("a preset with the same name is replaced") {
        ask("preset.save", R"("name":"Warm")");
        CHECK(result() == json(warm));
        screen.engine->parameters().set(0, 0);
        ask("preset.load", R"("id":"user:Warm")");
        CHECK(screen.engine->parameters().get(0) == -30);
    }
    SUBCASE("only the user's presets can be deleted") {
        ask("preset.delete", R"("id":"factory:Init")");
        CHECK(error() == "E_READ_ONLY");
        ask("preset.delete", R"("id":"user:Warm")");
        CHECK(result() == "null");
        CHECK(!fs::exists(file));
        ask("preset.delete", R"("id":"user:Warm")");
        CHECK(error() == "E_PRESET_NOT_FOUND");
        ask("preset.list", "");
        CHECK(result() == json(R"([{"id":"factory:Init","name":"Init","source":"factory"}])"));
    }
    SUBCASE("an id does not lead out of the folder") {
        for (const std::string id : {"user:../factory/Init", "user:", "Warm", ""}) {
            ask("preset.load", R"("id":")" + id + "\"");
            CHECK(error() == "E_PRESET_NOT_FOUND");
        }
    }
    SUBCASE("names have to fit a file") {
        for (const auto& name : {std::string(), std::string("a/b"), std::string("a:b"), std::string(".."), std::string(65, 'a')}) {
            ask("preset.save", R"("name":")" + name + "\"");
            CHECK(error() == "E_BAD_ARGS");
        }
        std::string longest;
        for (int i = 0; i < 64; ++i) longest += "홀";
        ask("preset.save", R"("name":")" + longest + "\"");
        CHECK(result() == json(R"({"id":"user:)" + longest + R"(","name":")" + longest + R"(","source":"user"})"));
        CHECK(fs::is_regular_file(screen.folder.path / "user" / fromUtf8(longest + ".r2preset")));
    }
    SUBCASE("a damaged file changes nothing") {
        std::ofstream(file, std::ios::binary) << "damaged";
        ask("preset.load", R"("id":"user:Warm")");
        CHECK(error() == "E_IO");
        CHECK(screen.engine->parameters().get(0) == -30);
        CHECK(screen.takeEdits().empty());
    }
    SUBCASE("a new page does not get the answers of the last one") {
        screen.say(call(++req, "preset.load", R"("id":"user:Warm")"));
        screen.connect();
        ask("preset.list", "");
        CHECK(result().find("user:Warm") != std::string::npos);
        CHECK(screen.engine->parameters().get(0) == -30);
    }
}

TEST_CASE("the screen follows the host's transport") {
    Screen screen;
    screen.connect();
    const auto data = [&](const char* type) {
        const auto message = screen.only();
        CHECK(textOf(message["t"]) == type);
        return choc::json::toString(message["data"]);
    };
    const auto json = [](const std::string& text) { return choc::json::toString(parsed(text)); };
    screen.transport.playing = true;
    screen.update();
    CHECK(screen.sent.empty());

    SUBCASE("its state when that changes") {
        screen.transport = {};
        screen.say(R"("t":"subscribe","topic":"transport")");
        screen.update();
        CHECK(data("event") == json(R"({"playing":null,"recording":null,"bpm":null,"timeSignature":null,"loop":null,"beats":null,"seconds":null})"));
        screen.transport = {true, false, 120.5, {{3, 4}}, {{0, 16}}, 3.5, 1.75};
        screen.update();
        CHECK(data("event") == json(R"({"playing":true,"recording":false,"bpm":120.5,"timeSignature":[3,4],"loop":{"start":0,"end":16},"beats":3.5,"seconds":1.75})"));
        screen.transport.beats = 4;
        screen.transport.seconds = 2;
        screen.say(R"("t":"subscribe","topic":"transport")");
        screen.update();
        CHECK(screen.sent.empty());
        screen.say(R"("t":"ui.visible","visible":false)");
        screen.transport.loop.reset();
        screen.update();
        CHECK(data("event").find(R"("loop": null)") != std::string::npos);
        screen.say(R"("t":"unsubscribe","topic":"transport")");
        screen.transport.playing = false;
        screen.update();
        CHECK(screen.sent.empty());
        screen.say(R"("t":"subscribe","topic":"transport")");
        screen.update();
        CHECK(screen.sent.size() == 1);
        screen.sent.clear();
        screen.connect();
        screen.transport.playing = true;
        screen.update();
        CHECK(screen.sent.empty());
    }
    SUBCASE("its position in every frame") {
        screen.say(R"("t":"subscribe","topic":"transport.position")");
        screen.transport.beats = 3.5;
        screen.update();
        CHECK(data("frame") == json(R"({"transport":{"beats":3.5,"seconds":null}})"));
        screen.say(R"("t":"frame.ack","seq":1)");
        screen.transport.seconds = 2;
        screen.update();
        CHECK(data("frame") == json(R"({"transport":{"beats":3.5,"seconds":2}})"));
        screen.say(R"("t":"frame.ack","seq":2)");
        screen.say(R"("t":"ui.visible","visible":false)");
        screen.update();
        CHECK(screen.sent.empty());
        screen.say(R"("t":"ui.visible","visible":true)");
        screen.say(R"("t":"unsubscribe","topic":"transport.position")");
        screen.update();
        CHECK(screen.sent.empty());
    }
}

TEST_CASE("the screen plays MIDI") {
    Screen screen;
    screen.connect();
    screen.say(R"("t":"midi.send","events":[[0,144,60,100],[0.012,128,60,0]])");
    CHECK(screen.sent.empty());
    REQUIRE(screen.played.size() == 2);
    CHECK(screen.played[0].bytes == std::array<uint8_t, 3>{144, 60, 100});
    CHECK(screen.played[1].seconds == 0.012);
    CHECK(screen.played[1].bytes == std::array<uint8_t, 3>{128, 60, 0});

    screen.hasMidiRoom = false;
    screen.say(R"("t":"midi.send","events":[])");
    CHECK(screen.sent.empty());
    screen.say(R"("t":"midi.send","events":[[0,144,60,100]])");
    CHECK(screen.error() == "E_TOO_LARGE");
    for (const char* event : {"[0,144,60]", "[0,127,60,0]", "[0,256,60,0]", "[0,144,128,0]", "[0,144,60,-1]", "[-1,144,60,0]", "1"}) {
        CAPTURE(event);
        screen.say(R"("t":"midi.send","events":[)" + std::string(event) + "]");
        CHECK(screen.error() == "E_MALFORMED");
    }
}

TEST_CASE("the screen sees the MIDI that comes in") {
    Screen screen;
    screen.connect();
    screen.received = {{0, {144, 60, 100}}};
    screen.update();
    CHECK(screen.sent.empty());
    screen.say(R"("t":"subscribe","topic":"midi")");
    screen.update();
    CHECK(screen.sent.empty());  // That was before.

    screen.received = {{0, {144, 60, 100}}, {0.5, {128, 60, 0}}};
    screen.update();
    REQUIRE(screen.sent.size() == 1);
    CHECK(screen.sent[0].find(R"("name":"midi","data":{"events":[[0,144,60,100],[0.5,128,60,0]]})") != std::string::npos);
    screen.sent.clear();
    screen.update();
    CHECK(screen.sent.empty());

    screen.say(R"("t":"ui.visible","visible":false)");
    screen.received = {{0, {144, 62, 100}}};
    screen.update();
    CHECK(screen.sent.empty());
    screen.say(R"("t":"ui.visible","visible":true)");
    screen.update();
    CHECK(screen.sent.size() == 1);
    screen.sent.clear();
    screen.say(R"("t":"unsubscribe","topic":"midi")");
    screen.received = {{0, {144, 64, 100}}};
    screen.update();
    CHECK(screen.sent.empty());
}

TEST_CASE("files are reported without their path") {
    Screen screen;
    screen.connect();
    REQUIRE(screen.session.chooseFile("room", "/secret/gone.wav"));
    screen.session.finishLoading();
    screen.update();
    REQUIRE(screen.sent.size() == 1);
    CHECK(screen.sent[0].find("secret") == std::string::npos);
    const auto event = screen.only();
    CHECK(textOf(event["name"]) == "resource");
    CHECK(textOf(event["data"]["status"]) == "missing");
    screen.update();
    CHECK(screen.sent.empty());
}

TEST_CASE("a restored state makes a new hello") {
    Screen screen;
    screen.connect();
    screen.say(R"("t":"ui.set","data":{"tab":"eq"})");
    CHECK(screen.takeEdits() == "state ");
    screen.engine->parameters().set(0, -12);
    const auto saved = screen.session.save().value();
    screen.engine->parameters().set(0, 0);
    std::string problem;
    REQUIRE(screen.session.restore(saved, problem));
    screen.bridge->stateRestored();
    const auto hello = screen.only();
    CHECK(hello["parameters"][0]["value"].getWithDefault<double>(0) == -12);
    CHECK(textOf(hello["ui"]["tab"]) == "eq");
    screen.update();
    CHECK(screen.sent.empty());

    screen.bridge->stateRestored("The file is damaged");
    REQUIRE(screen.sent.size() == 2);
    const auto event = parsed(screen.sent[1]);
    CHECK(textOf(event["name"]) == "state.restoreFailed");
    CHECK(textOf(event["data"]["message"]) == "The file is damaged");
}

#if defined(__APPLE__)
TEST_CASE("a sandboxed plugin keeps its presets in its container") {
    PluginInfo plugin;
    plugin.vendor = "Vendor";
    plugin.name = "A/B";
    const std::filesystem::path home = std::getenv("HOME");
    CHECK(userPresetFolder(plugin) == home / "Library/Audio/Presets/Vendor/A_B");
    setenv("APP_SANDBOX_CONTAINER_ID", "com.vendor.test", 1);
    const auto folder = userPresetFolder(plugin);
    unsetenv("APP_SANDBOX_CONTAINER_ID");
    CHECK(folder == home / "Library/Application Support/Vendor/A_B/Presets");
}
#endif
