#include "engine/parameter_text.h"

#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>

#include "engine/json.h"
#include "engine/parameters.h"

namespace react2ap {
namespace {

// The power that puts the center of a skew scale at 0.5.
double skewPower(const Parameter& p) { return std::log(0.5) / std::log((p.scale.center - p.min) / (p.max - p.min)); }

// Independent of the language settings of the host.
std::string fixed(double value, int decimals) {
    const double unit = std::pow(10.0, decimals);
    const double rounded = std::round(value * unit) / unit;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out.setf(std::ios::fixed);
    out.precision(decimals);
    out << (rounded == 0 ? 0.0 : rounded);  // Never "-0.0".
    return out.str();
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string_view trimmed(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

std::optional<double> factorOf(const std::string& unit, const std::string& wanted) {
    if (unit.empty() || unit == lower(wanted)) return 1;
    if (wanted == "Hz" && (unit == "khz" || unit == "k")) return 1000;
    if (wanted == "ms" && unit == "s") return 1000;
    if (wanted == "s" && unit == "ms") return 0.001;
    return {};
}

}  // namespace

double toNormalized(const Parameter& p, double value) {
    value = std::clamp(value, p.min, p.max);
    const double share = p.scale.kind == ScaleKind::log ? std::log(value / p.min) / std::log(p.max / p.min)
                                                        : (value - p.min) / (p.max - p.min);
    return std::clamp(p.scale.kind == ScaleKind::skew ? std::pow(share, skewPower(p)) : share, 0.0, 1.0);
}

double fromNormalized(const Parameter& p, double normalized) {
    const double share = std::clamp(normalized, 0.0, 1.0);
    if (share == 0) return p.min;
    if (share == 1) return p.max;
    if (p.scale.kind == ScaleKind::log) return p.min * std::pow(p.max / p.min, share);
    return p.min + (p.max - p.min) * (p.scale.kind == ScaleKind::skew ? std::pow(share, 1 / skewPower(p)) : share);
}

std::string valueToText(const Parameter& p, double value) {
    if (p.type == ParamType::bool_) return value >= 0.5 ? "On" : "Off";
    value = constrainValue(p, value);
    if (p.type == ParamType::choice) return p.options[static_cast<size_t>(value)];
    if (p.type == ParamType::int_) return fixed(value, 0) + (p.unit.empty() ? "" : " " + p.unit);
    if (p.unit.empty()) return fixed(value, 2);
    // What rounds to 1000.0 Hz already counts as 1 kHz.
    if (p.unit == "Hz" && value >= 999.95) return fixed(value / 1000, 2) + " kHz";
    const bool isCoarse = p.unit == "Hz" || p.unit == "dB" || p.unit == "%" || p.unit == "cents";
    return fixed(value, isCoarse ? 1 : 2) + " " + p.unit;
}

std::optional<double> textToValue(const Parameter& p, std::string_view text) {
    text = trimmed(text);
    const auto wanted = lower(text);
    if (p.type == ParamType::choice) {
        for (size_t i = 0; i < p.options.size(); ++i)
            if (lower(p.options[i]) == wanted) return static_cast<double>(i);
        return {};
    }
    if (p.type == ParamType::bool_) {
        if (wanted == "on" || wanted == "true" || wanted == "1") return 1;
        if (wanted == "off" || wanted == "false" || wanted == "0") return 0;
        return {};
    }
    // Split by hand, because streams take the first letters of some units for a part of the number.
    const auto end = std::min(text.find_first_not_of("+-.,0123456789"), text.size());
    std::string digits(text.substr(0, end));
    std::replace(digits.begin(), digits.end(), ',', '.');
    std::istringstream in(digits);
    in.imbue(std::locale::classic());
    double value = 0;
    if (!(in >> value) || in.peek() != std::istringstream::traits_type::eof()) return {};
    const auto factor = factorOf(lower(trimmed(text.substr(end))), p.unit);
    if (!factor) return {};
    return constrainValue(p, value * *factor);
}

std::string valueToJson(const Parameter& parameter, double value) {
    switch (parameter.type) {
        case ParamType::bool_: return value != 0 ? "true" : "false";
        case ParamType::choice: return jsonString(parameter.options[static_cast<size_t>(value)]);
        case ParamType::int_: return jsonNumber(static_cast<int64_t>(value));
        case ParamType::float_: break;
    }
    return jsonNumber(static_cast<float>(value));
}

std::optional<double> valueFromJson(const Parameter& parameter, const std::variant<bool, double, std::string>& value) {
    switch (parameter.type) {
        case ParamType::float_:
        case ParamType::int_:
            if (const auto* number = std::get_if<double>(&value)) return *number;
            break;
        case ParamType::bool_:
            if (const auto* on = std::get_if<bool>(&value)) return *on ? 1 : 0;
            break;
        case ParamType::choice:
            if (const auto* option = std::get_if<std::string>(&value)) {
                const auto found = std::find(parameter.options.begin(), parameter.options.end(), *option);
                if (found != parameter.options.end()) return static_cast<double>(found - parameter.options.begin());
            }
            break;
    }
    return {};
}

}  // namespace react2ap
