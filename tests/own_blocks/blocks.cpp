// A library as a plugin developer would write it, for own_blocks_test.cpp. Uses only the public headers.
#include <array>
#include <cmath>
#include <vector>

#include "react2ap/block.h"

namespace {

using namespace react2ap::own;

struct Boost : Block {
    static constexpr const char* name = "boost";
    static constexpr const char* shapes[] = {"clean", "inverted"};
    static constexpr react2ap_setting settings[] = {number("amount", "dB", -24, 24, 6), choice("shape", shapes, 0)};

    void process(const react2ap_process_info& info) override {
        const Value amount(info, 0), shape(info, 1);
        const double sign = shape[0] > 0 ? -1 : 1;
        for (int c = 0; c < info.output_channels; ++c)
            for (int i = 0; i < info.frames; ++i)
                info.output[c][i] = static_cast<float>(info.input[c][i] * sign * std::pow(10, amount[i] / 20));
    }
};

// Delays by its latency and adds the sidechain.
struct Late : Block {
    static constexpr const char* name = "late";
    static constexpr int32_t versions[] = {1, 2};
    static constexpr bool hasSidechain = true;
    static constexpr react2ap_setting settings[] = {changesLatency(integer("samples", "samples", 1, 4096, 100))};

    explicit Late(int newVersion) : version(newVersion) {}

    bool prepare(const react2ap_prepare_info& info) override {
        length = static_cast<size_t>(info.values[0].points[0]);
        for (auto& line : lines) line.assign(length, 0.0f);
        return true;
    }
    int latency() const override { return static_cast<int>(length); }
    void reset(const react2ap_value*) override {
        for (auto& line : lines) line.assign(length, 0.0f);
        next = 0;
    }
    void process(const react2ap_process_info& info) override {
        const float gain = version == 2 ? 0.5f : 1.0f;
        for (int i = 0; i < info.frames; ++i) {
            for (int c = 0; c < info.output_channels; ++c) {
                auto& kept = lines[static_cast<size_t>(c)][next];
                const float sound = (info.input[c][i] + info.sidechain[c][i]) * gain;
                info.output[c][i] = kept;
                kept = sound;
            }
            next = (next + 1) % length;
        }
    }

private:
    int version;
    size_t length = 1, next = 0;
    std::array<std::vector<float>, 2> lines;
};

struct Broken : Block {
    static constexpr const char* name = "broken";
    bool prepare(const react2ap_prepare_info&) override { throw 1; }
    void process(const react2ap_process_info&) override {}
};

}  // namespace

REACT2AP_BLOCKS(Boost, Late, Broken)
