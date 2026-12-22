// The presets on disk: the plugin's own in its bundle, and the user's. A preset is a state file without
// the screen's part. Called on the message thread; the files are used on a background thread.
#pragma once

#include <atomic>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "bridge/message.h"
#include "engine/graph.h"
#include "platform/background.h"

namespace react2ap {

enum class PresetSource { factory, user };

struct Preset {
    std::string id() const { return (source == PresetSource::factory ? "factory:" : "user:") + name; }

    std::string name;
    PresetSource source = PresetSource::user;
};

struct PresetAnswer {
    std::optional<MessageError> error;
    std::vector<Preset> presets;   // All of them after list(), the saved one after save().
    std::vector<std::byte> state;  // After load().
};

// Empty when the user's home folder is unknown. In a sandbox it is inside the container.
std::filesystem::path userPresetFolder(const PluginInfo& plugin);

class Presets {
public:
    using Done = std::function<void(const PresetAnswer&)>;

    // The folders need not exist. `onFinished` runs on a background thread when update() has something
    // to do.
    Presets(std::filesystem::path factoryFolder, std::filesystem::path userFolder, std::function<void()> onFinished = {});

    // Done in the order of the calls. update() calls `done`.
    void list(Done done);
    void load(std::string id, Done done);
    void save(std::string name, std::vector<std::byte> state, Done done);  // Replaces one with the same name.
    void remove(std::string id, Done done);
    void update();

private:
    struct Job {
        std::function<PresetAnswer()> work;
        Done done;
        PresetAnswer answer;
    };
    struct Folder {
        std::filesystem::path path;
        PresetSource source;
        std::vector<Preset> presets;
        std::optional<std::filesystem::file_time_type> changed;  // When `presets` was read.
    };

    void add(std::function<PresetAnswer()> work, Done done);
    void startNext();

    // On the background thread.
    void run();
    static void refresh(Folder& folder);
    std::filesystem::path find(std::string_view id) const;
    void write(const std::string& name, const std::vector<std::byte>& state);

    Folder factory, user;  // Belong to the background thread.
    std::deque<Job> waiting;
    Job job;  // Belongs to the background thread while the task is not done.
    bool running = false;
    std::atomic<bool> hasFinished{false};
    const std::function<void()> notify;
    BackgroundTask task;  // Last, so that it ends before what it uses.
};

}  // namespace react2ap
