// Parses JSON that may come from anywhere.
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "choc/text/choc_JSON.h"

namespace react2ap {

// Empty, with the reason in `message`, when the text is not valid. Never throws on bad input.
std::optional<choc::value::Value> parseJson(std::string_view json, std::string& message);

}  // namespace react2ap
