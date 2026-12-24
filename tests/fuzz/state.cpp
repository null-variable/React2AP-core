// Any bytes as a saved state. The length and the checksum are made right first, because otherwise
// almost every input would end there.
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "engine/checksum.h"
#include "engine/state.h"
#include "graph_json.h"

namespace {

using namespace react2ap;

Graph makeGraph() {
    test::Document d;
    d.parameters = test::floatParam("level", "dB", "-60", "0") + "," + test::boolParam("on", true) + "," +
                   test::choiceParam("mode", R"("soft","warm")", "soft");
    d.edges = test::edge("input_main:out", "output_main:in");
    d.resources = R"({"id":"ir","kind":"impulse","default":null,"userSelectable":true},)"
                  R"({"id":"ir2","kind":"impulse","default":null,"userSelectable":true})";
    auto parsed = parseGraph(d.json());
    if (!parsed.graph) std::abort();
    return std::move(*parsed.graph);
}

void put(std::vector<std::byte>& bytes, size_t position, uint64_t value, size_t size) {
    for (size_t i = 0; i < size; ++i) bytes[position + i] = static_cast<std::byte>(value >> (8 * i));
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static const Graph graph = makeGraph();
    const auto input = std::as_bytes(std::span(data, size));
    std::vector<std::byte> bytes(input.begin(), input.end());
    if (bytes.size() >= 32) {
        put(bytes, 16, bytes.size(), 8);
        put(bytes, 24, crc32(std::span(bytes).subspan(32)), 4);
    }

    std::string message;
    const auto state = readState(graph, bytes, message);
    if (!state) {
        if (message.empty()) std::abort();
        return 0;
    }
    // What was read can be saved and read again.
    const auto saved = writeState(graph, *state, EmbeddedFiles(state->resources));
    if (!saved) return 0;  // Too long.
    const auto again = readState(graph, *saved, message);
    if (!again || again->parameters != state->parameters) std::abort();
    return 0;
}
