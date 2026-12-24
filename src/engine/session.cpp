#include "engine/session.h"

#include <algorithm>
#include <exception>
#include <set>
#include <utility>

#include "engine/json.h"
#include "platform/files.h"
#include "resources/impulse.h"
#include "resources/sample.h"
#include "resources/wavetable.h"

namespace react2ap {
namespace {

std::shared_ptr<const ResourceFile> readFile(const std::filesystem::path& path) {
    auto bytes = readBytes(path);
    return bytes ? std::make_shared<ResourceFile>(std::move(*bytes)) : nullptr;
}

}  // namespace

Session::Session(Engine& newEngine, std::filesystem::path bundleFolder, std::function<void()> onLoaded)
    : engine(newEngine), bundle(std::move(bundleFolder)), slots(engine.graph().resources.size()),
      notify(std::move(onLoaded)), task([this] {
          load();
          hasLoaded = true;
          if (notify) notify();
      }) {
    state.resources.resize(slots.size());
    for (size_t i = 0; i < slots.size(); ++i) useResource(i);
}

bool Session::update() {
    if (!running || !hasLoaded.exchange(false)) return false;
    task.wait();  // Only for the last instructions of the task.
    finish();
    startNext();
    return true;
}

void Session::finishLoading() {
    while (running) {
        task.wait();
        update();
    }
}

const Resource* Session::findChoosable(std::string_view id) const {
    const auto* found = engine.graph().findResource(id);
    return found && found->userSelectable ? found : nullptr;
}

bool Session::chooseFile(std::string_view resource, const std::filesystem::path& file) {
    const auto* found = findChoosable(resource);
    if (!found) return false;
    unreadable.reset();
    Job next;
    next.chosen = true;
    next.path = file;
    request(static_cast<size_t>(found - engine.graph().resources.data()), std::move(next));
    return true;
}

bool Session::resetResource(std::string_view resource) {
    const auto* found = findChoosable(resource);
    if (!found) return false;
    unreadable.reset();
    const auto index = static_cast<size_t>(found - engine.graph().resources.data());
    state.resources[index] = {};
    filesChanged = true;
    useResource(index);
    return true;
}

bool Session::setUi(std::string_view json) {
    std::string message;
    const auto parsed = parseJson(json, message);
    if (!parsed) return false;
    // Formatted as after loading, so that the same state gives the same bytes.
    state.ui = choc::json::toString(*parsed);
    return true;
}

void Session::readParameters() {
    state.parameters.resize(engine.graph().parameters.size());
    for (size_t i = 0; i < state.parameters.size(); ++i) state.parameters[i] = engine.parameters().get(i);
}

std::optional<std::vector<std::byte>> Session::save() {
    readParameters();
    if (unreadable && state.parameters == parametersThen) return unreadable;
    unreadable.reset();
    return write(state);
}

std::optional<std::vector<std::byte>> Session::savePreset() {
    readParameters();
    auto preset = state;
    preset.ui.clear();
    return write(preset);
}

// `saved` has the resources of the current state.
std::optional<std::vector<std::byte>> Session::write(const PluginState& saved) {
    if (std::exchange(filesChanged, false)) files = EmbeddedFiles(state.resources);
    return writeState(engine.graph(), saved, files);
}

bool Session::loadPreset(std::span<const std::byte> bytes, std::string& message) {
    auto loaded = readState(engine.graph(), bytes, message);
    if (!loaded) return false;
    loaded->ui = state.ui;
    use(std::move(*loaded));
    return true;
}

bool Session::restore(std::span<const std::byte> bytes, std::string& message) {
    auto loaded = readState(engine.graph(), bytes, message);
    const bool readable = loaded.has_value();
    if (!readable) {
        loaded.emplace();
        for (const auto& parameter : engine.graph().parameters) loaded->parameters.push_back(parameter.defaultValue);
        loaded->resources.resize(slots.size());
    }
    use(std::move(*loaded));
    if (!readable) {
        unreadable.emplace(bytes.begin(), bytes.end());
        readParameters();
        parametersThen = state.parameters;
    }
    return readable;
}

void Session::use(PluginState next) {
    state = std::move(next);
    unreadable.reset();
    choiceSaved = false;
    filesChanged = true;
    engine.parameters().restore(state.parameters);
    for (size_t i = 0; i < slots.size(); ++i) useResource(i);
}

// Makes the engine use what the state says.
void Session::useResource(size_t index) {
    const auto& spec = engine.graph().resources[index];
    const auto& wanted = state.resources[index];
    auto& slot = slots[index];

    const auto stop = [&](ResourceStatus status) {
        ++slot.ticket;
        slot.waiting.reset();
        slot.status = status;
        slot.problem.clear();
        if (status == ResourceStatus::ready) return;
        slot.playing.reset();
        play(index, {});
    };
    Job next;
    switch (wanted.source) {
        case ResourceSource::none: return stop(ResourceStatus::empty);
        case ResourceSource::default_:
            if (!spec.defaultPath) return stop(ResourceStatus::empty);
            if (slot.playing && slot.playsDefault) return stop(ResourceStatus::ready);
            next.path = bundle / fromUtf8(*spec.defaultPath);
            break;
        case ResourceSource::embedded:
            if (!wanted.file) return stop(ResourceStatus::missing);
            if (slot.playing == wanted.file->hash) return stop(ResourceStatus::ready);
            next.file = wanted.file;
            break;
        case ResourceSource::path:
            if (slot.playing == wanted.hash) return stop(ResourceStatus::ready);
            next.path = fromUtf8(wanted.path);
            break;
    }
    request(index, std::move(next));
}

// Hands the content to the engine, which ignores those of the other kinds.
void Session::play(size_t index, const Job& loaded) {
    const auto& id = engine.graph().resources[index].id;
    engine.setImpulse(id, loaded.impulse);
    engine.setSample(id, loaded.sample);
    engine.setWavetable(id, loaded.wavetable);
}

void Session::request(size_t index, Job next) {
    auto& slot = slots[index];
    next.resource = index;
    next.ticket = ++slot.ticket;
    slot.waiting = std::move(next);
    slot.status = ResourceStatus::loading;
    slot.problem.clear();
    startNext();
}

void Session::startNext() {
    if (running) return;
    for (auto& slot : slots) {
        if (!slot.waiting) continue;
        job = std::move(*slot.waiting);
        slot.waiting.reset();
        running = true;
        task.start();
        return;
    }
}

// On the background thread.
void Session::load() {
    try {
        if (!job.file) job.file = readFile(job.path);
        if (!job.file) {
            job.missing = true;
            return;
        }
        const auto& bytes = job.file->bytes;
        switch (engine.graph().resources[job.resource].kind) {
            case ResourceKind::impulse: job.impulse = decodeImpulse(bytes, job.message); break;
            case ResourceKind::sample: job.sample = decodeSample(bytes, job.message); break;
            case ResourceKind::wavetable: job.wavetable = decodeWavetable(bytes, job.message); break;
        }
    } catch (const std::exception& e) {  // Out of memory.
        job.message = e.what();
    }
}

void Session::finish() {
    running = false;
    const auto done = std::exchange(job, {});
    auto& slot = slots[done.resource];
    if (done.ticket != slot.ticket) return;

    auto& current = state.resources[done.resource];
    if (done.file && (done.chosen || current.source == ResourceSource::path)) {
        // A file that is used by its path may have changed since the state was saved.
        const bool embeds = done.chosen && done.file->bytes.size() <= maxEmbeddedFile;
        current = {embeds ? ResourceSource::embedded : ResourceSource::path, toUtf8(done.path.filename()),
                   embeds ? done.file : nullptr, toUtf8(done.path), done.file->bytes.size(), done.file->hash};
        limitEmbedded();
        filesChanged = true;
        if (done.chosen) choiceSaved = true;
    }
    const bool loaded = done.impulse || done.sample || done.wavetable;
    slot.status = loaded ? ResourceStatus::ready : done.missing ? ResourceStatus::missing : ResourceStatus::failed;
    slot.problem = loaded || done.missing ? std::string() : done.message;
    slot.playing.reset();
    if (loaded) slot.playing = done.file->hash;
    slot.playsDefault = current.source == ResourceSource::default_;
    play(done.resource, done);
}

// Turns the largest files into paths until the rest is small enough. Files that came with a state have
// no path and stay.
void Session::limitEmbedded() {
    for (;;) {
        uint64_t total = 0;
        std::set<Sha256> counted;
        ResourceState* largest = nullptr;
        for (auto& resource : state.resources) {
            if (resource.source != ResourceSource::embedded || !resource.file) continue;
            if (counted.insert(resource.file->hash).second) total += resource.file->bytes.size();
            if (!resource.path.empty() && (!largest || resource.file->bytes.size() > largest->file->bytes.size()))
                largest = &resource;
        }
        if (total <= maxEmbeddedTotal || !largest) return;
        largest->source = ResourceSource::path;
        largest->file.reset();
    }
}

}  // namespace react2ap
