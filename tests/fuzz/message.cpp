// Any text as messages from the screen, one on each line.
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bridge/bridge.h"
#include "graph_json.h"

namespace {

using namespace react2ap;

std::string graphText() {
    test::Document d;
    d.hasKeys = true;
    d.parameters = test::floatParam("level", "dB", "-60", "0") + "," + test::boolParam("solo", false) + "," +
                   test::choiceParam("mode", R"("soft","warm")", "warm");
    d.nodes = test::node("n", "meter") + "," + test::node("g", "gain", R"("db":{"param":"level"})");
    d.edges = test::edge("input_main:out", "n:in") + "," + test::edge("n:out", "g:in") + "," +
              test::edge("g:out", "output_main:in");
    d.resources = R"({"id":"room","kind":"impulse","default":null,"userSelectable":true})";
    d.streams = R"({"id":"s","node":"n","kind":"meter"})";
    return d.json();
}

struct OpenDialog final : FileDialog {};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static const std::string document = graphText();
    auto parsed = parseGraph(document);
    if (!parsed.graph) std::abort();
    std::vector<GraphError> errors;
    const auto engine = Engine::create(std::move(*parsed.graph), errors);
    if (!engine) std::abort();
    Session session{*engine, "."};
    Presets presets{"/dev/null/factory", "/dev/null/user"};  // Cannot exist, so nothing is written.
    Bridge bridge{*engine, session, presets, HostInfo{"Fuzz", {}, "clap", false},
                  BridgeCallbacks{[](const std::string&) {}, [](size_t) {}, [](size_t, double) {}, [](size_t) {}, [] {},
                                  [](ScreenSize wanted) -> std::optional<ScreenSize> { return wanted; },
                                  [](FileDialog::Done) { return std::make_unique<OpenDialog>(); }, [] {},
                                  [] { return Transport{}; }, [](const std::vector<TimedMidi>&) { return true; },
                                  [] { return std::vector<TimedMidi>{}; }}};
    engine->activate(48000, 512);
    bridge.setAudio({48000, 512, 0});
    bridge.receive(R"({"v":1,"t":"ready","protocol":"1.0","sdk":"0.1.0"})");

    std::string_view rest(reinterpret_cast<const char*>(data), size);
    while (!rest.empty()) {
        const auto end = rest.find('\n');
        bridge.receive(rest.substr(0, end));
        bridge.update(1.0 / Bridge::frameRate);
        if (end == std::string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    return 0;
}
