// Any bytes as a WAV, AIFF or FLAC file that the user chose.
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>

#include "resources/impulse.h"
#include "resources/sample.h"
#include "resources/wavetable.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    using namespace react2ap;
    const auto file = std::as_bytes(std::span(data, size));
    const auto check = [&](auto decode) {
        std::string message;
        if (!decode(message) && message.empty()) std::abort();  // The user has to see a reason.
    };
    check([&](std::string& message) { return decodeImpulse(file, message) != nullptr; });
    check([&](std::string& message) { return decodeSample(file, message) != nullptr; });
    check([&](std::string& message) { return decodeWavetable(file, message) != nullptr; });
    return 0;
}
