// Blocks from a plugin's own library, which tests/own_blocks builds.
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "apps/runner/render.h"
#include "clap_host.h"
#include "engine/block_library.h"
#include "rendering.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

#if defined(_WIN32)
constexpr const char* installedName = "blocks.dll";
#elif defined(__APPLE__)
constexpr const char* installedName = "blocks.dylib";
#else
constexpr const char* installedName = "blocks.so";
#endif

std::shared_ptr<const BlockLibrary> ownBlocks() {
    std::vector<GraphError> errors;
    auto library = BlockLibrary::load(REACT2AP_OWN_BLOCKS, errors);
    for (const auto& e : errors) MESSAGE(e.code << " " << e.path << " " << e.message);
    REQUIRE(library);
    return library;
}

std::unique_ptr<Engine> engineWith(const std::string& json) {
    auto parsed = parseGraph(json, ownBlocks());
    for (const auto& e : parsed.errors) MESSAGE(e.code << " " << e.path << " " << e.message);
    REQUIRE(parsed.graph);
    std::vector<GraphError> errors;
    auto engine = Engine::create(std::move(*parsed.graph), errors);
    REQUIRE(engine);
    return engine;
}

Stereo play(const Document& d, const Stereo& input, int bufferSize = 512, const std::vector<Event>& events = {}) {
    const auto engine = engineWith(d.json());
    engine->activate(48000, bufferSize);
    return run(*engine, input, bufferSize, events);
}

Stereo scaled(Stereo sound, float factor) {
    for (auto& channel : sound)
        for (auto& sample : channel) sample *= factor;
    return sound;
}

std::vector<std::string> refusal(const char* file) {
    std::vector<GraphError> errors;
    CHECK(BlockLibrary::load(file, errors) == nullptr);
    std::vector<std::string> out;
    for (const auto& e : errors) {
        CHECK(e.code == "E_BLOCK_LIBRARY");
        out.push_back(e.path + ": " + e.message);
    }
    return out;
}

}  // namespace

TEST_CASE("own blocks run with constant settings") {
    const auto input = noise(9600);
    const auto out = play(chain("boost", R"("amount":{"const":-6},"shape":{"const":"inverted"})"), input);
    CHECK(largestDifference(out, scaled(input, -std::pow(10.0f, -6.0f / 20))) < 1e-6f);
}

TEST_CASE("own blocks sound the same at every buffer size while settings move") {
    auto d = chain("boost", R"("amount":{"mod":"l","amount":0.5,"base":{"param":"level"}})",
                   floatParam("level", "dB", "-24", "0"));
    d.nodes += "," + node("l", "lfo", R"("rate":{"const":5})");
    const auto input = noise(24000);
    const std::vector<Event> events{{5000, "level", -12}};
    const auto expected = play(d, input, 512, events);
    CHECK(largestDifference(expected, input) > 0.01f);
    for (const int size : {1, 37, 4096}) {
        CAPTURE(size);
        CHECK(largestDifference(play(d, input, size, events), expected) < 1e-5f);
    }
}

TEST_CASE("own blocks report latency, also while bypassed") {
    auto d = chain("late", R"("samples":{"const":300})");
    const auto input = noise(9600);
    CHECK(engineWith(d.json())->latencySamples() == 0);  // Not active yet.
    const auto engine = engineWith(d.json());
    engine->activate(48000, 512);
    CHECK(engine->latencySamples() == 300);
    CHECK(largestDifference(run(*engine, input, 512), delayed(input, 300)) == 0);

    d.nodes = replaceAll(d.nodes, R"("bypass":null)", R"("bypass":{"const":true})");
    CHECK(largestDifference(play(d, input), delayed(input, 300)) == 0);
}

TEST_CASE("own blocks have versions and a sidechain") {
    auto d = chain("late", R"("samples":{"const":10})");
    d.edges += "," + edge("input_main:out", "n:sidechain");
    const auto input = noise(4800);
    CHECK(largestDifference(play(d, input), delayed(scaled(input, 2), 10)) == 0);
    d.nodes = replaceAll(d.nodes, R"("version":1)", R"("version":2)");
    CHECK(largestDifference(play(d, input), delayed(input, 10)) == 0);
    d.nodes = replaceAll(d.nodes, R"("version":2)", R"("version":3)");
    const auto parsed = parseGraph(d.json(), ownBlocks());
    REQUIRE(parsed.errors.size() == 1);
    CHECK(parsed.errors[0].code == "E_UNKNOWN_BLOCK");
}

TEST_CASE("an own block that fails to prepare is silent") {
    const auto out = play(chain("broken", ""), noise(4800));
    CHECK(largestDifference(out, constant(4800, 0, 0)) == 0);
}

TEST_CASE("own blocks belong to one plugin") {
    const auto json = chain("boost", "").json();
    CHECK(parseGraph(json, ownBlocks()).graph);
    const auto without = parseGraph(json);
    REQUIRE(without.errors.size() == 1);
    CHECK(without.errors[0].code == "E_UNKNOWN_BLOCK");
}

TEST_CASE("libraries that do not fit are refused") {
    const auto other = refusal(REACT2AP_OTHER_INTERFACE);
    REQUIRE(other.size() == 1);
    CHECK(other[0].find("Build it again") != std::string::npos);
    CHECK(refusal("no-such-library").size() == 1);
    CHECK(refusal(REACT2AP_BAD_BLOCKS) == std::vector<std::string>{
        "gain: The engine already has a block with this name",
        "odd.level: Unknown unit: volts",
        "odd.level: The default is out of range"});
}

TEST_CASE("a library can be replaced while it is in use") {
    const auto folder = fs::temp_directory_path() / "react2ap-replaced-blocks-test";
    fs::create_directories(folder);
    const auto install = [&](const char* library) {
        fs::copy_file(library, folder / "next", fs::copy_options::overwrite_existing);
        fs::rename(folder / "next", folder / installedName);
    };
    install(REACT2AP_OWN_BLOCKS);
    std::vector<GraphError> errors;
    const auto first = loadOwnBlocks(folder, errors, true);
    REQUIRE(first);
    install(REACT2AP_OTHER_INTERFACE);
    CHECK(loadOwnBlocks(folder, errors, true) == nullptr);
    CHECK(errors.size() == 1);
    CHECK(first->find("boost"));
    std::error_code ignored;
    fs::remove_all(folder, ignored);
}

TEST_CASE("the catalog of a library has the form of blocks.json") {
    const auto json = catalogToJson(ownBlocks()->blocks());
    CHECK(json.find(R"("amount": { "kind": "float", "unit": "dB", "min": -24, "max": 24, "default": 6, "scale": { "kind": "linear" }, "accepts": ["const", "param", "mod"] })") != std::string::npos);
    CHECK(json.find(R"("options": ["clean", "inverted"], "default": "clean")") != std::string::npos);
    CHECK(json.find(R"("versions": [1, 2])") != std::string::npos);
    CHECK(json.find(R"("sidechain": "audio")") != std::string::npos);
}

TEST_CASE("a built plugin runs its own blocks") {
    const auto json = chain("boost", R"("amount":{"const":0},"shape":{"const":"inverted"})").json();
    // One after the other, because hosts of the same binary share what the first one loaded.
    const auto last = [&](const char* library) {
        Host host(json, false, library, installedName);
        host.activate();
        return host.run(0.5f, 4800, 512).back();
    };
    CHECK(last(REACT2AP_OWN_BLOCKS) == doctest::Approx(-0.5f));
    CHECK(last(REACT2AP_OTHER_INTERFACE) == 0);
}

TEST_CASE("the runner takes the library from the folder of graph.json") {
    const auto folder = fs::temp_directory_path() / "react2ap-own-blocks-test";
    fs::create_directories(folder);
    std::ofstream(folder / "graph.json", std::ios::binary) << chain("boost", R"("amount":{"const":0})").json();
    RenderJob job;
    job.graph = folder / "graph.json";
    job.bundle = folder / "resources";  // Only for resources.
    job.input = Signal{SignalKind::sine, 1000, 1, -12};

    const auto install = [&](const char* library) {
        fs::copy_file(library, folder / installedName, fs::copy_options::overwrite_existing);
    };
    install(REACT2AP_OWN_BLOCKS);
    std::vector<GraphError> errors;
    const auto result = react2ap::render(job, errors);
    CHECK(errors.empty());
    REQUIRE(result);
    CHECK(result->peakDb == doctest::Approx(-12).epsilon(0.001));

    fs::remove(folder / installedName);
    install(REACT2AP_OTHER_INTERFACE);
    CHECK(!react2ap::render(job, errors));
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].code == "E_BLOCK_LIBRARY");
    std::error_code ignored;
    fs::remove_all(folder, ignored);
}
