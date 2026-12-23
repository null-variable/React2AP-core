// The checks that need the whole graph: ports, cycles, nesting, feedback delay and streams.
#pragma once

#include <vector>

#include "engine/graph.h"

namespace react2ap {

inline constexpr size_t maxGraphNodes = 4096;

// The furthest the sources can move the setting, as a share of its range.
double largestAmount(const Graph& graph, const ModRef& ref);

// Expects a graph whose nodes and settings already passed parsing.
void checkConnections(const Graph& graph, std::vector<GraphError>& errors);

}  // namespace react2ap
