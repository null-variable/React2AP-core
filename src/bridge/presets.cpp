#include "bridge/presets.h"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <random>
#include <system_error>
#include <utility>

#include "platform/files.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace react2ap {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view extension = ".r2preset";
constexpr std::string_view factoryPrefix = "factory:", userPrefix = "user:";
constexpr std::ptrdiff_t maxNameLength = 64;

[[noreturn]] void fail(const char* code, std::string text) { throw MessageError{code, std::move(text), {}}; }

bool fitsFileName(char c) {
    const auto byte = static_cast<unsigned char>(c);
    return byte >= 0x20 && byte != 0x7F && std::string_view(R"(/\:*?"<>|)").find(c) == std::string_view::npos;
}

// Files that start with a dot are hidden, and some systems add such files of their own.
bool isPresetName(std::string_view name) {
    const auto length = std::count_if(name.begin(), name.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; });
    return length >= 1 && length <= maxNameLength && name[0] != '.' && std::all_of(name.begin(), name.end(), fitsFileName);
}

std::string toFolderName(std::string name) {
    std::replace_if(name.begin(), name.end(), [](char c) { return !fitsFileName(c); }, '_');
    if (name == "." || name == "..") std::replace(name.begin(), name.end(), '.', '_');
    return name;
}

fs::path fileIn(const fs::path& folder, std::string_view name) {
    return folder / fromUtf8(std::string(name) + std::string(extension));
}

fs::path homeFolder() {
#if defined(_WIN32)
    // Not getenv, which loses the letters that the system's code page does not have.
    std::wstring home(GetEnvironmentVariableW(L"USERPROFILE", nullptr, 0), L'\0');
    home.resize(GetEnvironmentVariableW(L"USERPROFILE", home.data(), static_cast<DWORD>(home.size())));
    return home;
#else
    const char* home = std::getenv("HOME");
    return home ? home : "";
#endif
}

}  // namespace

fs::path userPresetFolder(const PluginInfo& plugin) {
    const auto home = homeFolder();
    if (home.empty()) return {};
    const auto vendor = fromUtf8(toFolderName(plugin.vendor)), name = fromUtf8(toFolderName(plugin.name));
#if defined(__APPLE__)
    // The container's Library/Audio is a link to the user's own folder, where a sandbox may not write.
    if (std::getenv("APP_SANDBOX_CONTAINER_ID"))
        return home / "Library" / "Application Support" / vendor / name / "Presets";
    return home / "Library" / "Audio" / "Presets" / vendor / name;
#elif defined(_WIN32)
    return home / "Documents" / vendor / name / "Presets";
#else
    return home / ".local" / "share" / vendor / name / "presets";
#endif
}

Presets::Presets(fs::path factoryFolder, fs::path userFolder, std::function<void()> onFinished)
    : factory{std::move(factoryFolder), PresetSource::factory, {}, {}}, user{std::move(userFolder), PresetSource::user, {}, {}},
      notify(std::move(onFinished)), task([this] {
          run();
          hasFinished = true;
          if (notify) notify();
      }) {}

void Presets::list(Done done) {
    add([this] {
        refresh(factory);
        refresh(user);
        PresetAnswer answer;
        answer.presets = factory.presets;
        answer.presets.insert(answer.presets.end(), user.presets.begin(), user.presets.end());
        return answer;
    }, std::move(done));
}

void Presets::load(std::string id, Done done) {
    add([this, id = std::move(id)] {
        auto state = readBytes(find(id));
        if (!state) fail("E_IO", "The preset '" + id + "' cannot be read");
        PresetAnswer answer;
        answer.state = std::move(*state);
        return answer;
    }, std::move(done));
}

void Presets::save(std::string name, std::vector<std::byte> state, Done done) {
    add([this, name = std::move(name), state = std::move(state)] {
        write(name, state);
        PresetAnswer answer;
        answer.presets.push_back({name, PresetSource::user});
        return answer;
    }, std::move(done));
}

void Presets::remove(std::string id, Done done) {
    add([this, id = std::move(id)] {
        if (id.starts_with(factoryPrefix)) fail("E_READ_ONLY", "The presets of the plugin cannot be deleted");
        const auto file = find(id);
        user.changed.reset();
        std::error_code error;
        if (!fs::remove(file, error)) fail("E_IO", "The preset '" + id + "' cannot be deleted");
        return PresetAnswer{};
    }, std::move(done));
}

void Presets::update() {
    if (!running || !hasFinished.exchange(false)) return;
    task.wait();  // Only for the last instructions of the task.
    running = false;
    const auto finished = std::exchange(job, {});
    startNext();
    finished.done(finished.answer);
}

void Presets::add(std::function<PresetAnswer()> work, Done done) {
    waiting.push_back({std::move(work), std::move(done), {}});
    startNext();
}

void Presets::startNext() {
    if (running || waiting.empty()) return;
    job = std::move(waiting.front());
    waiting.pop_front();
    running = true;
    task.start();
}

// ---- On the background thread

void Presets::run() {
    try {
        job.answer = job.work();
    } catch (const MessageError& error) {
        job.answer.error = error;
    } catch (const std::exception& error) {  // Out of memory.
        job.answer.error = MessageError{"E_INTERNAL", error.what(), {}};
    }
}

// Reads the folder only when files have come or gone, which changes its time.
void Presets::refresh(Folder& folder) {
    std::error_code error;
    const auto changed = fs::last_write_time(folder.path, error);
    if (error) {
        folder.presets.clear();
        folder.changed.reset();
        return;
    }
    if (folder.changed == changed) return;
    folder.presets.clear();
    for (fs::directory_iterator entry(folder.path, error), end; !error && entry != end; entry.increment(error)) {
        std::error_code problem;
        const auto& path = entry->path();
        if (path.extension() != extension || !entry->is_regular_file(problem)) continue;
        if (auto name = toUtf8(path.stem()); isPresetName(name)) folder.presets.push_back({std::move(name), folder.source});
    }
    std::sort(folder.presets.begin(), folder.presets.end(), [](const Preset& a, const Preset& b) { return a.name < b.name; });
    folder.changed = error ? std::nullopt : std::optional(changed);
}

// The name is checked, so that an id never leads out of the folder.
fs::path Presets::find(std::string_view id) const {
    for (const auto& [prefix, folder] : {std::pair(factoryPrefix, &factory), std::pair(userPrefix, &user)}) {
        if (!id.starts_with(prefix) || folder->path.empty()) continue;
        const auto name = id.substr(prefix.size());
        std::error_code error;
        if (!isPresetName(name)) break;
        if (auto file = fileIn(folder->path, name); fs::is_regular_file(file, error)) return file;
    }
    fail("E_PRESET_NOT_FOUND", "There is no preset '" + std::string(id) + "'");
}

// Writes a second file first, so that a failure leaves the old preset as it was.
void Presets::write(const std::string& name, const std::vector<std::byte>& state) {
    if (!isPresetName(name)) fail("E_BAD_ARGS", "'" + name + "' cannot be the name of a preset");
    if (user.path.empty()) fail("E_IO", "There is no folder for presets");
    std::error_code error;
    fs::create_directories(user.path, error);
    user.changed.reset();
    const auto draft = user.path / (".draft-" + std::to_string(std::random_device{}()));
    std::ofstream out(draft, std::ios::binary);
    out.write(reinterpret_cast<const char*>(state.data()), static_cast<std::streamsize>(state.size()));
    out.close();
    if (out) fs::rename(draft, fileIn(user.path, name), error);
    if (out && !error) return;
    fs::remove(draft, error);
    fail("E_IO", "The preset '" + name + "' cannot be written");
}

}  // namespace react2ap
