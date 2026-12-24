// Any text as graph.json.
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/engine.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    using namespace react2ap;
    auto parsed = parseGraph({reinterpret_cast<const char*>(data), size});
    if (!parsed.graph) {
        if (parsed.errors.empty()) std::abort();  // A refusal needs a reason.
        return 0;
    }
    std::vector<GraphError> errors;
    if (!Engine::create(std::move(*parsed.graph), errors) && errors.empty()) std::abort();
    return 0;
}
