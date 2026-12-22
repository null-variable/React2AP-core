// Parses JSON that may come from anywhere, and writes the parts of it that need care.
#pragma once

#include <charconv>
#include <optional>
#include <string>
#include <string_view>

#include "choc/text/choc_JSON.h"

namespace react2ap {

// Empty, with the reason in `message`, when the text is not valid. Never throws on bad input.
std::optional<choc::value::Value> parseJson(std::string_view json, std::string& message);

// With quotes. Not named quoted: for a std::string, that would find std::quoted.
inline std::string jsonString(std::string_view text) { return choc::json::getEscapedQuotedString(text); }

// The shortest text that reads back as the same number, which must be finite.
template <typename Number>
std::string jsonNumber(Number value) {
    char buffer[32];
    return {buffer, std::to_chars(buffer, buffer + sizeof buffer, value).ptr};
}

}  // namespace react2ap
