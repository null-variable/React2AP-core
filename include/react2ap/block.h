// Write a plugin's own blocks in C++20. A block is a class with a name, settings and the functions of
// react2ap::own::Block, and REACT2AP_BLOCKS exports it from the library:
//
//   struct Boost : react2ap::own::Block {
//       static constexpr const char* name = "boost";
//       static constexpr react2ap_setting settings[] = {react2ap::own::number("amount", "dB", 0, 24, 6)};
//       void process(const react2ap_process_info& info) override { ... }
//   };
//   REACT2AP_BLOCKS(Boost)
#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>

#include "react2ap/block_library.h"

namespace react2ap::own {

// ---- Settings

constexpr react2ap_setting number(const char* name, const char* unit, double minimum, double maximum,
                                  double defaultValue) {
    react2ap_setting s{};
    s.name = name;
    s.kind = REACT2AP_FLOAT;
    s.unit = unit;
    s.minimum = minimum;
    s.maximum = maximum;
    s.default_value = defaultValue;
    return s;
}

// For frequencies and times. The minimum must be above 0.
constexpr react2ap_setting logNumber(const char* name, const char* unit, double minimum, double maximum,
                                     double defaultValue) {
    auto s = number(name, unit, minimum, maximum, defaultValue);
    s.is_log = 1;
    return s;
}

constexpr react2ap_setting integer(const char* name, const char* unit, int minimum, int maximum, int defaultValue) {
    auto s = number(name, unit, minimum, maximum, defaultValue);
    s.kind = REACT2AP_INT;
    return s;
}

constexpr react2ap_setting toggle(const char* name, bool defaultValue) {
    react2ap_setting s{};
    s.name = name;
    s.kind = REACT2AP_BOOL;
    s.default_value = defaultValue ? 1 : 0;
    return s;
}

// The options must be a static array. The default is an index.
template <size_t count>
constexpr react2ap_setting choice(const char* name, const char* const (&options)[count], int defaultIndex) {
    react2ap_setting s{};
    s.name = name;
    s.kind = REACT2AP_CHOICE;
    s.options = options;
    s.option_count = static_cast<uint32_t>(count);
    s.default_value = defaultIndex;
    return s;
}

// The setting then holds still between activations, so prepare may use it for the latency.
constexpr react2ap_setting changesLatency(react2ap_setting s) {
    s.changes_latency = 1;
    return s;
}

// The value of a setting at each sample of a process call.
class Value {
public:
    Value(const react2ap_process_info& info, size_t setting) : value(info.values[setting]), phase(info.phase) {}

    double operator[](int sample) const {
        if (!value.is_moving) return value.points[0];
        const int position = phase + sample;
        const double* from = value.points + position / REACT2AP_CONTROL_INTERVAL;
        const int rest = position % REACT2AP_CONTROL_INTERVAL;
        return rest == 0 ? from[0] : from[0] + (from[1] - from[0]) * rest / REACT2AP_CONTROL_INTERVAL;
    }

private:
    const react2ap_value& value;
    int phase;
};

// ---- Blocks

// The functions of react2ap_block. A class may also have a constructor that takes the version.
class Block {
public:
    virtual ~Block() = default;

    // Message thread. Allocates everything that process needs. False or an exception keeps the block silent.
    virtual bool prepare(const react2ap_prepare_info& /*info*/) { return true; }
    virtual int latency() const { return 0; }

    // Audio thread: no allocation, locks, files, waiting or exceptions.
    virtual void reset(const react2ap_value* /*values*/) {}
    virtual void process(const react2ap_process_info& info) = 0;
    virtual int64_t tail() const { return 0; }
};

// The class may have `settings`, `versions` (otherwise 1), `hasSidechain` and `isStereo`.
template <typename T>
react2ap_block describe() {
    static constexpr int32_t firstVersion[] = {1};
    react2ap_block b{};
    b.name = T::name;
    b.versions = firstVersion;
    b.version_count = 1;
    if constexpr (requires { T::versions; }) {
        b.versions = std::data(T::versions);
        b.version_count = static_cast<uint32_t>(std::size(T::versions));
    }
    if constexpr (requires { T::settings; }) {
        b.settings = std::data(T::settings);
        b.setting_count = static_cast<uint32_t>(std::size(T::settings));
    }
    if constexpr (requires { T::hasSidechain; }) b.has_sidechain = T::hasSidechain;
    if constexpr (requires { T::isStereo; }) b.is_stereo = T::isStereo;

    b.create = [](int32_t version) -> void* {
        try {
            if constexpr (requires { T(version); }) return static_cast<Block*>(new T(version));
            else return static_cast<Block*>(new T());
        } catch (...) {
            return nullptr;
        }
    };
    b.destroy = [](void* block) { delete static_cast<Block*>(block); };
    b.prepare = [](void* block, const react2ap_prepare_info* info) -> int32_t {
        try {
            return static_cast<Block*>(block)->prepare(*info);
        } catch (...) {
            return 0;
        }
    };
    b.latency = [](void* block) -> int32_t { return static_cast<Block*>(block)->latency(); };
    b.reset = [](void* block, const react2ap_value* values) { static_cast<Block*>(block)->reset(values); };
    b.process = [](void* block, const react2ap_process_info* info) { static_cast<Block*>(block)->process(*info); };
    b.tail = [](void* block) -> int64_t { return static_cast<Block*>(block)->tail(); };
    return b;
}

template <typename... Blocks>
const react2ap_block_library* library() {
    static const react2ap_block blocks[] = {describe<Blocks>()...};
    static const react2ap_block_library all{REACT2AP_BLOCK_INTERFACE, sizeof...(Blocks), blocks};
    return &all;
}

}  // namespace react2ap::own

// Once in the library, outside of any namespace, with all block classes.
#define REACT2AP_BLOCKS(...) \
    extern "C" REACT2AP_EXPORT const react2ap_block_library* react2ap_blocks(void) { \
        return react2ap::own::library<__VA_ARGS__>(); \
    }
