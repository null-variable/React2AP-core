#include "bridge/versions.h"

#include "bridge/message.h"
#include "engine/graph.h"

namespace react2ap {

std::string versionsToJson() {
    return std::string("{\n  \"engine\": \"") + REACT2AP_VERSION + "\",\n  \"protocol\": \"" + protocolVersion +
           "\",\n  \"graph\": \"" + std::to_string(graphMajor) + "." + std::to_string(graphMinor) + "\"\n}\n";
}

}  // namespace react2ap
