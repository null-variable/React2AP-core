// Plugin versions, such as 1.2.0.
#pragma once

#include <array>
#include <string>

namespace react2ap {

bool isSemver(const std::string& text);
// The three numbers of a valid version.
std::array<int, 3> versionNumbers(const std::string& text);

}  // namespace react2ap
