// Block catalog: which settings and ports every block has. The C++ specs are the source of truth;
// contracts/blocks.json is generated from them.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engine/graph.h"

struct react2ap_block;

namespace react2ap {

// Entry count limits for table settings.
inline constexpr int minTableLength = 2;
inline constexpr int maxTableLength = 4096;

enum class SettingKind { float_, int_, bool_, choice, string, table, resource };

// Forms a setting accepts, combined as bits.
enum Accepts : uint8_t {
    acceptsConst = 1,
    acceptsParam = 2,
    acceptsBeats = 4,
    acceptsMod = 8,
    acceptsResource = 16,
};

struct SettingSpec {
    std::string name;
    SettingKind kind = SettingKind::float_;
    std::string unit;  // Empty means null.
    double min = 0, max = 0;  // Numbers only. For tables, the range of each entry.
    // Empty for string and resource settings, which are required, and for numbers whose default
    // depends on the block's band count.
    std::optional<ConstValue> defaultValue;
    Scale scale;
    std::vector<std::string> options;
    ResourceKind resourceKind = ResourceKind::impulse;  // Resource settings only.
    uint8_t accepts = acceptsConst;
    bool changesLatency = false;
    bool acceptsChoiceIndex = false;  // An int that also takes a choice parameter's option index.
    int minCount = 0;                 // Exists only when BlockSpec::countSetting is at least this.
    bool canBeEmpty = false;          // A resource setting that may be left out.

    bool isRequired() const { return !canBeEmpty && (kind == SettingKind::string || kind == SettingKind::resource); }
};

struct PortSpec {
    std::string name;
    PortKind kind = PortKind::audio;
    bool isInput = false;
    int minCount = 0;  // Same meaning as SettingSpec::minCount.
};

enum class LatencyKind { none, fixed, settings };
enum class TailKind { none, fixed, settings, infinite };
enum class ChannelRule { same, stereo, none };
enum class ModSource { none, unipolar, bipolar };  // The range of a source: 0 to 1, or -1 to 1.

struct BlockSpec {
    std::string name;
    std::vector<int> versions;
    std::vector<PortSpec> ports;
    std::vector<SettingSpec> settings;
    LatencyKind latency = LatencyKind::none;
    TailKind tail = TailKind::none;
    ChannelRule channels = ChannelRule::same;
    ModSource modSource = ModSource::none;
    std::string countSetting;  // The constant int that sets how many numbered ports or settings exist.
    const react2ap_block* own = nullptr;  // Only for blocks of a plugin's library: their code.

    const SettingSpec* findSetting(std::string_view settingName) const;
    const PortSpec* findPort(std::string_view portName, bool isInput) const;
};

std::span<const BlockSpec> blockCatalog();
const BlockSpec* findBlock(std::string_view name);

// The contents of contracts/blocks.json. Deterministic: same catalog, same bytes.
std::string catalogToJson(std::span<const BlockSpec> blocks = blockCatalog());

// Where a value lies in the setting's range, from 0 to 1 on its scale. Modulation adds up there.
double toShare(const SettingSpec& setting, double value);
double fromShare(const SettingSpec& setting, double share);

// The default of a numbered frequency, which depends on how many bands the block has.
double defaultFrequency(const BlockSpec& block, const SettingSpec& setting, int count);

}  // namespace react2ap
