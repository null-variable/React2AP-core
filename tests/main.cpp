#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

// A thread of AudioToolbox reads the parameter tree of an AUv3 unit, which is only written while the unit is
// created. ThreadSanitizer cannot see how the framework hands the unit to that thread, so it reports a race.
extern "C" const char* __tsan_default_suppressions();
extern "C" const char* __tsan_default_suppressions() {
    return "race:AUScheduledParameterRefresher2::invalidateParameter\n";
}
