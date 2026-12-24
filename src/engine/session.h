// What a plugin instance keeps besides its engine: the files its resources use, the screen's state, and
// saving and restoring all of it. Everything here runs on the message thread.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/engine.h"
#include "engine/state.h"
#include "platform/background.h"

namespace react2ap {

// Larger files are saved as a path instead of with their content.
inline constexpr uint64_t maxEmbeddedFile = 64ull * 1024 * 1024;
inline constexpr uint64_t maxEmbeddedTotal = 256ull * 1024 * 1024;

enum class ResourceStatus { empty, loading, ready, missing, failed };

class Session {
public:
    // The engine must outlive the session. Default resources are found in `bundleFolder`. `onLoaded`
    // runs on a background thread when update() has something to do.
    Session(Engine& engine, std::filesystem::path bundleFolder, std::function<void()> onLoaded = {});

    // Takes over a file that has finished loading. True when a resource changed.
    bool update();
    // Blocks until all files are loaded, for rendering that starts right after a restore.
    void finishLoading();

    // Whether there is such a resource and the user may choose its file.
    bool isChoosable(std::string_view resource) const { return findChoosable(resource) != nullptr; }
    // True once after a chosen file has become part of the state.
    bool takeChange() { return std::exchange(choiceSaved, false); }

    // Both return false when there is no such resource or the user may not choose it. A file that is
    // being loaded replaces the current one, also in the state, only when it is ready.
    bool chooseFile(std::string_view resource, const std::filesystem::path& file);
    bool resetResource(std::string_view resource);

    ResourceStatus status(size_t resource) const { return slots[resource].status; }
    const std::string& problem(size_t resource) const { return slots[resource].problem; }  // When failed.
    const ResourceState& resource(size_t index) const { return state.resources[index]; }

    // JSON text. False when it is not valid.
    bool setUi(std::string_view json);
    const std::string& ui() const { return state.ui; }

    // Empty when the state is too long to save.
    std::optional<std::vector<std::byte>> save();
    // When this fails, with the reason in `message`, everything is set to its default. save() then
    // returns the same bytes again until a parameter or resource changes, so that nothing is lost.
    bool restore(std::span<const std::byte> bytes, std::string& message);

    // A preset is a state without the screen's part. Loading one keeps that part, and changes nothing
    // when it fails.
    std::optional<std::vector<std::byte>> savePreset();
    bool loadPreset(std::span<const std::byte> bytes, std::string& message);

private:
    struct Job {
        size_t resource = 0;
        uint64_t ticket = 0;
        bool chosen = false;  // By the user, so the state changes too.
        std::filesystem::path path;  // Read when there is no file yet.
        std::shared_ptr<const ResourceFile> file;
        // Results. Only the one of the resource's kind is set, and none when loading failed.
        std::shared_ptr<const Impulse> impulse;
        std::shared_ptr<const Sample> sample;
        std::shared_ptr<const Wavetable> wavetable;
        bool missing = false;
        std::string message;
    };
    struct Slot {
        ResourceStatus status = ResourceStatus::empty;
        std::string problem;
        uint64_t ticket = 0;  // Goes up with every request, which makes earlier jobs out of date.
        std::optional<Job> waiting;
        std::optional<Sha256> playing;  // The file the engine uses.
        bool playsDefault = false;      // Whether that is the default one.
    };

    const Resource* findChoosable(std::string_view id) const;
    void readParameters();
    std::optional<std::vector<std::byte>> write(const PluginState& saved);
    void use(PluginState next);
    void useResource(size_t index);
    void play(size_t index, const Job& loaded);
    void request(size_t index, Job next);
    void startNext();
    void finish();
    void load();
    void limitEmbedded();

    Engine& engine;
    const std::filesystem::path bundle;
    PluginState state;
    std::vector<Slot> slots;
    EmbeddedFiles files;
    bool filesChanged = false;
    bool choiceSaved = false;
    std::optional<std::vector<std::byte>> unreadable;
    std::vector<double> parametersThen;  // When the unreadable state came in.

    Job job;  // Belongs to the background thread while the task is not done.
    bool running = false;
    std::atomic<bool> hasLoaded{false};
    const std::function<void()> notify;
    BackgroundTask task;  // Last, so that it ends before what it uses.
};

}  // namespace react2ap
