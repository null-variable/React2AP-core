// The audio devices that the user has chosen in the system's settings.
#pragma once

#include <cstdint>
#include <string>

namespace react2ap {

// Identifies the device. Empty when there is none.
std::string defaultDevice(bool isInput);
// The rate that the default output runs at. 0 when it is not known.
uint32_t defaultOutputRate();

}  // namespace react2ap
