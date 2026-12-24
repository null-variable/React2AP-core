#include "app_memory.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <system_error>

#include "engine/json.h"
#include "platform/files.h"

namespace react2ap {
namespace {

constexpr const char* settingsName = "settings.json";
constexpr const char* stateName = "state";

struct NamedSignal {
    Signal signal;
    std::string_view name;
};
constexpr std::array<NamedSignal, 4> signalNames{
    {{Signal::silence, "silence"}, {Signal::sine, "sine"}, {Signal::noise, "noise"}, {Signal::device, "device"}}};

}  // namespace

std::filesystem::path appDataFolder(const PluginInfo& plugin) {
    const auto home = homeFolder();
    if (home.empty()) return {};
#if defined(__APPLE__)
    return home / "Library" / "Application Support" / plugin.id;
#elif defined(_WIN32)
    return home / "AppData" / "Roaming" / plugin.id;
#else
    return home / ".local" / "share" / plugin.id;
#endif
}

AppSettings AppMemory::settings() const {
    AppSettings result;
    const auto bytes = folder.empty() ? std::nullopt : readBytes(folder / settingsName);
    if (!bytes) return result;
    std::string message;
    const auto json = parseJson({reinterpret_cast<const char*>(bytes->data()), bytes->size()}, message);
    if (!json || !json->isObject()) return result;
    if (json->hasObjectMember("signal") && (*json)["signal"].isString()) {
        const auto name = (*json)["signal"].getString();
        for (const auto& known : signalNames)
            if (known.name == name) result.signal = known.signal;
    }
    if (json->hasObjectMember("tempo")) {
        const auto tempo = (*json)["tempo"];
        if (tempo.isInt() || tempo.isFloat()) result.tempo = std::clamp(tempo.getWithDefault<double>(120), 20.0, 999.0);
    }
    if (json->hasObjectMember("keyboard")) result.keyboard = (*json)["keyboard"].getWithDefault<bool>(false);
    return result;
}

std::optional<std::vector<std::byte>> AppMemory::state() const {
    return folder.empty() ? std::nullopt : readBytes(folder / stateName);
}

bool AppMemory::save(const AppSettings& settings, std::span<const std::byte> state) const {
    if (folder.empty()) return false;
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    std::string_view signal = signalNames[0].name;
    for (const auto& known : signalNames)
        if (known.signal == settings.signal) signal = known.name;
    const std::string json = R"({"signal":)" + jsonString(signal) + R"(,"tempo":)" + jsonNumber(settings.tempo) + R"(,"keyboard":)" +
                             (settings.keyboard ? "true" : "false") + "}\n";
    const bool isStateSaved = state.empty() || replaceFile(folder / stateName, state);
    return replaceFile(folder / settingsName, std::as_bytes(std::span(json))) && isStateSaved;
}

}  // namespace react2ap
