// Parameter values as people read them, and on the 0 to 1 scale that hosts and knobs use.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "engine/graph.h"

namespace react2ap {

// Applies the parameter's scale. Only for float parameters.
double toNormalized(const Parameter& parameter, double value);
double fromNormalized(const Parameter& parameter, double normalized);

// Such as "1.00 kHz", "-3.0 dB", "On", or the name of the option.
std::string valueToText(const Parameter& parameter, double value);
// Also reads text without a unit. The result is within the range. Empty when the text makes no sense.
std::optional<double> textToValue(const Parameter& parameter, std::string_view text);

// As the state file and the screen write it: a number, true or false, or the name of the option.
std::string valueToJson(const Parameter& parameter, double value);
// The other way, not limited to the range yet. Empty when the value does not fit the type.
std::optional<double> valueFromJson(const Parameter& parameter, const std::variant<bool, double, std::string>& value);

}  // namespace react2ap
