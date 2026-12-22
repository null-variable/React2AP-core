#include "engine/semver.h"

#include <regex>

namespace react2ap {

bool isSemver(const std::string& text) {
    static const std::regex pattern(
        R"((0|[1-9]\d{0,8})\.(0|[1-9]\d{0,8})\.(0|[1-9]\d{0,8})(-[0-9A-Za-z.-]+)?(\+[0-9A-Za-z.-]+)?)");
    return text.size() <= 256 && std::regex_match(text, pattern);
}

std::array<int, 3> versionNumbers(const std::string& text) {
    std::array<int, 3> numbers{};
    size_t position = 0;
    for (auto& n : numbers) {
        size_t used = 0;
        n = std::stoi(text.substr(position), &used);
        position += used + 1;
    }
    return numbers;
}

}  // namespace react2ap
