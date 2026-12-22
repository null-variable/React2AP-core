#include "engine/state.h"

#include <random>
#include <string>
#include <string_view>

#include "doctest/doctest.h"
#include "graph_json.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

using Bytes = std::vector<std::byte>;

Bytes bytesOf(std::string_view text) {
    const auto bytes = std::as_bytes(std::span(text));
    return {bytes.begin(), bytes.end()};
}

Graph graphWith(const std::string& migrations = "") {
    Document d;
    d.parameters = floatParam("level", "dB", "-60", "0") + "," + boolParam("on", true) + "," +
                   choiceParam("mode", R"("soft","warm")", "soft");
    d.edges = edge("input_main:out", "output_main:in");
    d.resources = R"({"id":"ir","kind":"impulse","default":null,"userSelectable":true},)"
                  R"({"id":"ir2","kind":"impulse","default":null,"userSelectable":true},)"
                  R"({"id":"ir3","kind":"impulse","default":null,"userSelectable":true})";
    d.migrations = migrations;
    auto parsed = parseGraph(d.json());
    for (const auto& e : parsed.errors) MESSAGE(e.code << " " << e.path << " " << e.message);
    REQUIRE(parsed.graph);
    return std::move(*parsed.graph);
}

Bytes write(const Graph& graph, const PluginState& state) {
    auto bytes = writeState(graph, state, EmbeddedFiles(state.resources));
    REQUIRE(bytes);
    return std::move(*bytes);
}

void put(Bytes& bytes, size_t position, uint64_t value, size_t size) {
    for (size_t i = 0; i < size; ++i) bytes[position + i] = static_cast<std::byte>(value >> (8 * i));
}

// Makes the length and checksum right again after a change.
Bytes sealed(Bytes bytes) {
    put(bytes, 16, bytes.size(), 8);
    put(bytes, 24, crc32(std::span(bytes).subspan(32)), 4);
    return bytes;
}

Bytes fromJson(const std::string& json) {
    Bytes bytes = bytesOf("R2AP");
    bytes.resize(32);
    put(bytes, 4, 1, 2);
    put(bytes, 8, json.size(), 4);
    const auto text = bytesOf(json);
    bytes.insert(bytes.end(), text.begin(), text.end());
    return sealed(std::move(bytes));
}

std::string body(const std::string& parameters, const std::string& more = "", const std::string& version = "1.0.0") {
    return R"({"plugin":{"id":"com.vendor.myfilter","version":")" + version + R"("},"engine":"0.1.0","parameters":{)" +
           parameters + "}" + more + "}";
}

PluginState read(const Graph& graph, const Bytes& bytes) {
    std::string message;
    auto state = readState(graph, bytes, message);
    CAPTURE(message);
    REQUIRE(state);
    return std::move(*state);
}

std::string problem(const Graph& graph, const Bytes& bytes) {
    std::string message;
    CHECK(!readState(graph, bytes, message));
    return message;
}

}  // namespace

TEST_CASE("a state survives saving and loading") {
    const auto graph = graphWith();
    PluginState state;
    state.parameters = {static_cast<double>(-12.3f), 1, 1};  // Floats are kept in single precision.
    state.resources.resize(3);
    // An odd length, so that the next file needs padding.
    const auto shared = std::make_shared<ResourceFile>(bytesOf("a file"));
    state.resources[0] = {ResourceSource::embedded, "플레이트 \"1\" \xF0\x9F\x8E\xB5.wav", shared, "", 0, {}};
    state.resources[1] = {ResourceSource::embedded, "b.wav", std::make_shared<ResourceFile>(bytesOf("another one")), "", 0, {}};
    state.resources[2] = {ResourceSource::path, "big.wav", nullptr, "/sounds/big.wav", 70000000, shared->hash};
    state.ui = R"({"tab": "eq", "zoom": 1.5})";

    const auto bytes = write(graph, state);
    const auto loaded = read(graph, bytes);
    CHECK(loaded.parameters == state.parameters);
    REQUIRE(loaded.resources.size() == 3);
    for (size_t i = 0; i < 2; ++i) {
        CHECK(loaded.resources[i].source == ResourceSource::embedded);
        CHECK(loaded.resources[i].name == state.resources[i].name);
        REQUIRE(loaded.resources[i].file);
        CHECK(loaded.resources[i].file->bytes == state.resources[i].file->bytes);
        CHECK(loaded.resources[i].file->hash == state.resources[i].file->hash);
    }
    CHECK(loaded.resources[2].source == ResourceSource::path);
    CHECK(loaded.resources[2].path == "/sounds/big.wav");
    CHECK(loaded.resources[2].size == 70000000);
    CHECK(loaded.resources[2].hash == shared->hash);
    // The same state gives the same bytes, also after loading it.
    CHECK(write(graph, loaded) == write(graph, read(graph, write(graph, loaded))));
    CHECK(read(graph, write(graph, loaded)).ui == loaded.ui);
    CHECK(loaded.ui.find("1.5") != std::string::npos);
}

TEST_CASE("the layout of a state") {
    const auto graph = graphWith();
    PluginState state;
    state.parameters = {-0.1, 0, 0};
    state.resources.resize(3);
    const std::string wanted =
        R"({"plugin":{"id":"com.vendor.myfilter","version":"1.0.0"},"engine":"0.1.0","parameters":{"level":-0.1,"on":false,"mode":"soft"},)"
        R"("resources":{"ir":{"kind":"impulse","source":"default"},"ir2":{"kind":"impulse","source":"default"},"ir3":{"kind":"impulse","source":"default"}}})";
    CHECK(write(graph, state) == fromJson(wanted));

    // The same file in two places is stored once.
    const auto file = std::make_shared<ResourceFile>(bytesOf(std::string(1000, 'x')));
    state.resources[0] = state.resources[1] = {ResourceSource::embedded, "x.wav", file, "", 0, {}};
    const auto bytes = write(graph, state);
    CHECK(bytes[12] == std::byte{1});
    CHECK(bytes == sealed(bytes));
    CHECK(bytes.size() < 2000);
    CHECK((bytes.size() - 1000) % 8 == 0);
    const auto loaded = read(graph, bytes);
    CHECK(loaded.resources[0].file == loaded.resources[1].file);
}

TEST_CASE("values that do not fit are replaced") {
    const auto graph = graphWith();
    using Values = std::vector<double>;
    CHECK(read(graph, fromJson(body(R"("level":-200,"on":true,"mode":"warm","gone":3)"))).parameters == Values{-60, 1, 1});
    CHECK(read(graph, fromJson(body(R"("level":"loud","on":1,"mode":"other")"))).parameters == Values{0, 0, 0});
    CHECK(read(graph, fromJson(body(""))).parameters == Values{0, 0, 0});
    // A project saved by a later version.
    CHECK(read(graph, fromJson(body(R"("level":-6)", "", "9.0.0"))).parameters == Values{-6, 0, 0});

    const std::string hash(64, 'a');
    const auto state = read(graph, fromJson(body("", R"(,"resources":{"ir":{"kind":"impulse","source":"embedded","name":"a.wav","sha256":")" + hash +
                                                        R"("},"ir2":{"kind":"sample","source":"none"},"ir3":{"kind":"impulse","source":"none"},"x":3})")));
    CHECK(state.resources[0].source == ResourceSource::embedded);
    CHECK(!state.resources[0].file);
    CHECK(state.resources[1].source == ResourceSource::default_);
    CHECK(state.resources[2].source == ResourceSource::none);
    // A missing file keeps its name and hash when the project is saved again.
    const auto again = read(graph, write(graph, state));
    CHECK(again.resources[0].name == "a.wav");
    CHECK(toHex(again.resources[0].hash) == hash);
}

TEST_CASE("migrations bring old states up to date") {
    const auto graph = graphWith(R"({"before":"0.5.0","rename":{"gain":"level"}},{"before":"1.0.0","map":{"level":{"from":[0,1],"to":[-60,0]}}},)"
                                 R"({"before":"1.0.0","remove":["on"]},{"before":"1.0.0","set":{"mode":"warm","on":true}})");
    using Values = std::vector<double>;
    CHECK(read(graph, fromJson(body(R"("gain":0.5,"on":false)", "", "0.4.9"))).parameters == Values{-30, 1, 1});
    CHECK(read(graph, fromJson(body(R"("gain":0.5,"level":2,"mode":"soft")", "", "0.5.0"))).parameters == Values{0, 1, 0});
    CHECK(read(graph, fromJson(body(R"("level":-7)", "", "1.0.0"))).parameters == Values{-7, 0, 0});
}

TEST_CASE("states that cannot be used give a reason") {
    const auto graph = graphWith();
    const auto good = fromJson(body(R"("level":-6)"));
    CHECK(problem(graph, {}) == "Not a plugin state");
    CHECK(problem(graph, bytesOf(std::string(100, 'x'))) == "Not a plugin state");
    CHECK(problem(graph, Bytes(good.begin(), good.end() - 1)) == "The state is damaged");
    for (size_t i = 32; i < good.size(); ++i) {
        auto broken = good;
        broken[i] ^= std::byte{1};
        REQUIRE(problem(graph, broken) == "The state is damaged");
    }
    auto newer = good;
    put(newer, 4, 2, 2);
    CHECK(problem(graph, newer) == "The state was saved by a newer engine");
    CHECK(problem(graph, fromJson(replaceAll(body(""), "myfilter", "other"))) == "The state belongs to another plugin");
    CHECK(problem(graph, fromJson(body("", "", "new"))) == "The state has no valid plugin version");
    CHECK(problem(graph, fromJson("[]")) == "The state names no plugin");
    CHECK(problem(graph, fromJson("{")).starts_with("Invalid JSON"));
}

TEST_CASE("the screen's part is left out when it is too long") {
    const auto graph = graphWith();
    PluginState state;
    state.parameters = {0, 0, 0};
    state.resources.resize(3);
    state.ui = '"' + std::string(5 * 1024 * 1024, 'x') + '"';
    const auto bytes = write(graph, state);
    CHECK(bytes.size() < 1000);
    CHECK(read(graph, bytes).ui.empty());
}

TEST_CASE("damaged states with a right checksum do no harm") {
    const auto graph = graphWith();
    PluginState state;
    state.parameters = {-6, 1, 1};
    state.resources.resize(3);
    state.resources[0] = {ResourceSource::embedded, "a.wav", std::make_shared<ResourceFile>(bytesOf("content")), "", 0, {}};
    state.ui = R"({"a":[1,2.5,"x",null,true]})";
    const auto good = write(graph, state);
    std::mt19937 random(1);
    for (int i = 0; i < 20000; ++i) {
        auto bytes = good;
        for (auto changes = 1 + random() % 4; changes > 0; --changes)
            bytes[8 + random() % (bytes.size() - 8)] = static_cast<std::byte>(random());
        if (random() % 4 == 0) bytes.resize(32 + random() % (bytes.size() - 32));
        std::string message;
        const auto loaded = readState(graph, sealed(bytes), message);
        REQUIRE((loaded ? loaded->parameters.size() == 3 && loaded->resources.size() == 3 : !message.empty()));
    }
}
