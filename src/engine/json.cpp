#include "engine/json.h"

namespace react2ap {
namespace {

constexpr int maxJsonDepth = 64;

// choc recurses per nesting level, stops at the first NUL and ignores text after the document, so
// those cases are rejected here first. Returns null when the text is safe to parse.
const char* findStructuralProblem(std::string_view json) {
    int depth = 0;
    bool inString = false, ended = false;
    for (size_t i = 0; i < json.size(); ++i) {
        const char c = json[i];
        if (c == '\0') return "The file contains a NUL character";
        if (inString) {
            if (c == '\\') ++i;
            else if (c == '"') inString = false;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') continue;
        if (ended) return "Unexpected text after the end of the document";
        if (c == '"') inString = true;
        if (c == '{' || c == '[')
            if (++depth > maxJsonDepth) return "The document is nested too deeply";
        if ((c == '}' || c == ']') && --depth == 0) ended = true;
    }
    return nullptr;
}

}  // namespace

std::optional<choc::value::Value> parseJson(std::string_view json, std::string& message) {
    if (const auto* problem = findStructuralProblem(json)) {
        message = problem;
        return {};
    }
    try {
        // choc ignores the length of a string_view and reads up to a NUL, so it gets a copy that has one.
        return choc::json::parse(std::string(json));
    } catch (const std::exception& e) {  // Syntax errors and duplicate keys.
        message = std::string("Invalid JSON: ") + e.what();
        return {};
    }
}

}  // namespace react2ap
