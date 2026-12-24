// The current content of one resource of the graph.
#pragma once

#include "platform/shared_slot.h"

namespace react2ap {

struct Impulse;
class Sample;
class Wavetable;

// Only the slot of the resource's kind is ever filled.
struct ResourceSlot {
    SharedSlot<Impulse> impulse;
    SharedSlot<Sample> sample;
    SharedSlot<Wavetable> wavetable;
};

}  // namespace react2ap
