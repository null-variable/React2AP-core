#include "engine/block_library.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <set>
#include <string>
#include <utility>

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "react2ap/block_library.h"

namespace react2ap {
namespace {

static_assert(REACT2AP_CONTROL_INTERVAL == controlInterval);
static_assert(REACT2AP_ENDLESS_TAIL == infiniteTail);

#if defined(_WIN32)
constexpr const char* libraryName = "blocks.dll";
#elif defined(__APPLE__)
constexpr const char* libraryName = "blocks.dylib";
#else
constexpr const char* libraryName = "blocks.so";
#endif

void* openLibrary(const std::filesystem::path& file) {
#if defined(_WIN32)
    return LoadLibraryExW(file.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
#else
    return dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void closeLibrary(void* handle) {
#if defined(_WIN32)
    FreeLibrary(static_cast<HMODULE>(handle));
#else
    dlclose(handle);
#endif
}

react2ap_blocks_function findEntry(void* handle) {
#if defined(_WIN32)
    return reinterpret_cast<react2ap_blocks_function>(
        reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle), "react2ap_blocks")));
#else
    return reinterpret_cast<react2ap_blocks_function>(dlsym(handle, "react2ap_blocks"));
#endif
}

std::string textOf(const char* text) { return text ? text : ""; }

// Turns the description of one block into a catalog entry, and collects what is wrong with it.
class Reader {
public:
    Reader(const react2ap_block& b, std::vector<GraphError>& e) : block(b), errors(e), path(textOf(b.name)) {}

    BlockSpec read() {
        BlockSpec spec;
        spec.name = textOf(block.name);
        spec.own = &block;
        if (!isIdentifier(spec.name)) fail("Not a valid block name: " + spec.name);
        else if (findBlock(spec.name)) fail("The engine already has a block with this name");
        if (!block.create || !block.destroy || !block.prepare || !block.latency || !block.reset || !block.process ||
            !block.tail)
            fail("A function is missing");

        if (!block.versions || block.version_count == 0) fail("No versions");
        else spec.versions.assign(block.versions, block.versions + block.version_count);
        if (std::any_of(spec.versions.begin(), spec.versions.end(), [](int version) { return version < 1; }))
            fail("Versions start at 1");

        spec.ports = {{"in", PortKind::audio, true, 0}, {"out", PortKind::audio, false, 0}};
        if (block.has_sidechain) spec.ports.insert(spec.ports.begin() + 1, {"sidechain", PortKind::audio, true, 0});
        spec.latency = LatencyKind::settings;
        spec.tail = TailKind::settings;
        spec.channels = block.is_stereo ? ChannelRule::stereo : ChannelRule::same;

        if (block.setting_count > 0 && !block.settings) {
            fail("The settings are missing");
            return spec;
        }
        std::set<std::string> names;
        for (uint32_t i = 0; i < block.setting_count; ++i) {
            path = spec.name + "." + textOf(block.settings[i].name);
            spec.settings.push_back(readSetting(block.settings[i]));
            const auto& name = spec.settings.back().name;
            if (!isIdentifier(name) || name == "bypass") fail("Not a valid setting name");
            if (!names.insert(name).second) fail("Two settings have this name");
        }
        return spec;
    }

private:
    const react2ap_block& block;
    std::vector<GraphError>& errors;
    std::string path;

    void fail(std::string message) { errors.push_back({"E_BLOCK_LIBRARY", path, std::move(message)}); }

    SettingSpec readSetting(const react2ap_setting& from) {
        SettingSpec s;
        s.name = textOf(from.name);
        s.accepts = acceptsConst | acceptsParam;
        s.changesLatency = from.changes_latency != 0;
        switch (from.kind) {
            case REACT2AP_FLOAT:
                s.kind = SettingKind::float_;
                readNumber(from, s);
                s.accepts |= acceptsMod;
                if (s.unit == "Hz" || s.unit == "ms" || s.unit == "s") s.accepts |= acceptsBeats;
                if (from.is_log) {
                    s.scale.kind = ScaleKind::log;
                    if (!(s.min > 0)) fail("A logarithmic scale needs a minimum above 0");
                }
                if (s.changesLatency) fail("A float cannot change the latency");
                break;
            case REACT2AP_INT:
                s.kind = SettingKind::int_;
                readNumber(from, s);
                if (s.min != std::floor(s.min) || s.max != std::floor(s.max) ||
                    from.default_value != std::floor(from.default_value))
                    fail("Expected whole numbers");
                break;
            case REACT2AP_BOOL:
                s.kind = SettingKind::bool_;
                s.defaultValue = ConstValue{from.default_value != 0};
                break;
            case REACT2AP_CHOICE: readOptions(from, s); break;
            default: fail("Unknown kind of setting");
        }
        return s;
    }

    void readNumber(const react2ap_setting& from, SettingSpec& s) {
        s.unit = textOf(from.unit);
        s.min = from.minimum;
        s.max = from.maximum;
        s.defaultValue = ConstValue{from.default_value};
        if (!s.unit.empty() && !isUnit(s.unit)) fail("Unknown unit: " + s.unit);
        if (!std::isfinite(s.min) || !std::isfinite(s.max) || !(s.min < s.max))
            fail("The minimum must be below the maximum");
        else if (!(from.default_value >= s.min && from.default_value <= s.max)) fail("The default is out of range");
    }

    void readOptions(const react2ap_setting& from, SettingSpec& s) {
        s.kind = SettingKind::choice;
        for (uint32_t i = 0; from.options && i < from.option_count; ++i) {
            s.options.push_back(textOf(from.options[i]));
            if (!isIdentifier(s.options.back())) fail("Not a valid option: " + s.options.back());
        }
        if (std::set<std::string>(s.options.begin(), s.options.end()).size() != s.options.size())
            fail("Two options have the same name");
        const double index = from.default_value;
        if (index >= 0 && index < static_cast<double>(s.options.size()) && index == std::floor(index))
            s.defaultValue = ConstValue{s.options[static_cast<size_t>(index)]};
        else fail("The default is not the index of an option");
    }
};

class OwnBlock final : public Block {
public:
    OwnBlock(const BlockSpec& spec, int version, const Settings& from)
        : code(*spec.own), instance(code.create(version)), values(spec.settings.size()) {
        for (const auto& setting : spec.settings) settings.push_back(&from[setting.name]);
    }
    ~OwnBlock() override {
        if (instance) code.destroy(instance);
    }
    OwnBlock(const OwnBlock&) = delete;
    OwnBlock& operator=(const OwnBlock&) = delete;

    void prepare(const PrepareInfo& info) override {
        updateValues();
        sampleRate = info.sampleRate;
        hasSidechain = info.hasSidechain;
        silence.assign(static_cast<size_t>(info.maxFrames), 0.0f);
        const react2ap_prepare_info own{info.sampleRate,    info.maxFrames, info.inputChannels,
                                        info.outputChannels, hasSidechain,   values.data()};
        isReady = instance && code.prepare(instance, &own) != 0;
        latency = isReady ? std::max(code.latency(instance), 0) : 0;
    }

    void reset() override {
        if (!isReady) return;
        updateValues();
        code.reset(instance, values.data());
    }

    void process(const ProcessArgs& args) override {
        const auto& out = args.output();
        if (!isReady) {
            for (int c = 0; c < out.channelCount; ++c)
                std::fill_n(out.channels[static_cast<size_t>(c)], args.frames, 0.0f);
            return;
        }
        updateValues();
        const auto& in = args.inputs[0];
        react2ap_process_info info{};
        for (size_t c = 0; c < 2; ++c) {
            info.input[c] = in.channels[c];
            info.sidechain[c] = hasSidechain ? args.inputs[1].channels[c] : silence.data();
            info.output[c] = out.channels[out.channelCount > 1 ? c : 0];
        }
        info.input_channels = in.channelCount;
        info.sidechain_channels = hasSidechain ? args.inputs[1].channelCount : 1;
        info.output_channels = out.channelCount;
        info.frames = args.frames;
        info.phase = args.phase;
        info.position = args.position;
        info.is_offline = args.offline;
        info.tempo = args.beatsPerSample * 60 * sampleRate;
        info.is_playing = args.beat.has_value();
        info.beat = args.beat.value_or(0);
        info.values = values.data();
        code.process(instance, &info);
    }

    int latencySamples() const override { return latency; }
    int64_t tailSamples() const override {
        return isReady ? std::max<int64_t>(code.tail(instance), 0) : 0;
    }

private:
    const react2ap_block& code;
    void* instance;
    std::vector<const Setting*> settings;
    std::vector<react2ap_value> values;
    std::vector<float> silence;
    double sampleRate = 48000;
    int latency = 0;
    bool hasSidechain = false;
    bool isReady = false;

    void updateValues() {
        for (size_t i = 0; i < values.size(); ++i)
            values[i] = {settings[i]->points.data(), settings[i]->moving, settings[i]->maximum};
    }
};

}  // namespace

std::shared_ptr<const BlockLibrary> BlockLibrary::load(const std::filesystem::path& file,
                                                       std::vector<GraphError>& errors, bool fromCopy) {
    const auto before = errors.size();
    const auto fail = [&](std::string message) {
        errors.push_back({"E_BLOCK_LIBRARY", "", std::move(message)});
        return nullptr;
    };
    const std::shared_ptr<BlockLibrary> library(new BlockLibrary);
    std::error_code error;
    auto source = std::filesystem::absolute(file, error);
    if (fromCopy) {
        std::random_device random;
        const auto name = "react2ap-" + std::to_string(random()) + "-" + std::to_string(random());
        library->copy = std::filesystem::temp_directory_path(error) / name;
        library->copy += file.extension();
        std::filesystem::copy_file(source, library->copy, error);
        if (error) return fail("Cannot copy the library with the plugin's own blocks: " + error.message());
        source = library->copy;
    }
    library->handle = openLibrary(source);
    if (!library->handle) return fail("The library with the plugin's own blocks does not load on this system");
    const auto entry = findEntry(library->handle);
    const auto* content = entry ? entry() : nullptr;
    if (!content) return fail("The library does not export react2ap_blocks");
    if (content->interface_version != REACT2AP_BLOCK_INTERFACE)
        return fail("The library is made for block interface " + std::to_string(content->interface_version) +
                    ", but this engine has " + std::to_string(REACT2AP_BLOCK_INTERFACE) + ". Build it again");
    if (content->block_count > 0 && !content->blocks) return fail("The blocks are missing");
    for (uint32_t i = 0; i < content->block_count; ++i) {
        auto spec = Reader(content->blocks[i], errors).read();
        if (library->find(spec.name)) fail("Two blocks have the name " + spec.name);
        library->specs.push_back(std::move(spec));
    }
    return errors.size() == before ? library : nullptr;
}

BlockLibrary::~BlockLibrary() {
    if (handle) closeLibrary(handle);
    std::error_code ignored;
    if (!copy.empty()) std::filesystem::remove(copy, ignored);
}

const BlockSpec* BlockLibrary::find(std::string_view name) const {
    for (const auto& spec : specs)
        if (spec.name == name) return &spec;
    return nullptr;
}

std::shared_ptr<const BlockLibrary> loadOwnBlocks(const std::filesystem::path& folder, std::vector<GraphError>& errors,
                                                  bool fromCopy) {
    const auto file = folder / libraryName;
    std::error_code error;
    return std::filesystem::exists(file, error) ? BlockLibrary::load(file, errors, fromCopy) : nullptr;
}

std::unique_ptr<Block> makeOwnBlock(const BlockSpec& spec, int version, const Settings& settings) {
    return std::make_unique<OwnBlock>(spec, version, settings);
}

}  // namespace react2ap
