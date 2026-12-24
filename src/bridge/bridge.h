// Connects the plugin's screen to the engine with JSON messages, whatever shows the screen.
// Everything here runs on the message thread.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "bridge/message.h"
#include "bridge/presets.h"
#include "bridge/screen.h"
#include "engine/engine.h"
#include "engine/session.h"

namespace react2ap {

struct HostInfo {
    std::optional<std::string> name, version;
    std::string format;  // "clap", "vst3", "au", "auv3", "standalone" or "devhost".
    bool offline = false;
};

struct AudioInfo {
    double sampleRate = 0;
    int maxBlockSize = 0;
    int latency = 0;  // In samples, as reported to the host.
};

// What the host plays. Empty where the host does not tell.
struct Transport {
    std::optional<bool> playing, recording;
    std::optional<double> tempo;  // In BPM.
    std::optional<std::array<int, 2>> timeSignature;
    std::optional<std::array<double, 2>> loop;  // Start and end in quarter notes. Also empty when looping is off.
    std::optional<double> beats, seconds;       // The song position, in quarter notes and in seconds.
};

// A dialog in which the user chooses a file. Deleting it closes it.
class FileDialog {
public:
    // With nothing when the user cancels. Called at most once, never before the dialog has been returned
    // and never after it is deleted. The call may delete it.
    using Done = std::function<void(std::optional<std::filesystem::path>)>;
    virtual ~FileDialog() = default;
};

// What the bridge needs from the plugin. Parameters are given by their index, values in their own unit.
struct BridgeCallbacks {
    std::function<void(const std::string&)> send;  // One message to the screen.
    std::function<void(size_t)> beginEdit;
    std::function<void(size_t, double)> changeValue;  // The engine already has the value.
    std::function<void(size_t)> endEdit;
    std::function<void()> stateChanged;  // Something other than a parameter that is saved.
    // Returns the size the window has afterwards, or nothing when the host refuses.
    std::function<std::optional<ScreenSize>(ScreenSize)> resize;
    // Null when there is no dialog to show.
    std::function<std::unique_ptr<FileDialog>(FileDialog::Done)> chooseFile;
    std::function<void()> presetLoaded;  // All parameters and resources may have changed.
    std::function<Transport()> transport;  // As of the last audio buffer.
    // To the engine's MIDI input, starting with the next audio buffer. False when there is no room for them.
    std::function<bool(const std::vector<TimedMidi>&)> sendMidi;
    // The MIDI that has come into the engine since the last call, only the newest events if there are many.
    std::function<std::vector<TimedMidi>()> takeMidi;
};

class Bridge {
public:
    // How often update() is meant to be called, in Hz.
    static constexpr int frameRate = 60;

    // The engine, the session and the presets must outlive the bridge, and the presets must not be
    // updated after its end.
    Bridge(Engine& engine, Session& session, Presets& presets, HostInfo host, BridgeCallbacks callbacks);
    ~Bridge();
    Bridge(const Bridge&) = delete;
    Bridge& operator=(const Bridge&) = delete;

    // One message from the screen.
    void receive(std::string_view text);
    // Once for each screen frame, `seconds` after the last one. Sends what has changed.
    void update(double seconds);
    // The screen is gone. Ends open edits and all subscriptions.
    void disconnect();

    // After each activation.
    void setAudio(const AudioInfo& info);
    void setOffline(bool offline) { host.offline = offline; }
    // After Session::restore. `problem` says why it failed.
    void stateRestored(const std::optional<std::string>& problem = std::nullopt);

private:
    struct ParameterStatus {
        double sent = 0;
        bool editing = false;
        bool due = false;  // Goes out with the next params even if it has not changed.
        std::optional<double> confirmed;  // Set by the screen during an edit.
    };

    void handle(const ReadyMessage& message);
    void handle(const ParamBeginMessage& message);
    void handle(const ParamSetMessage& message);
    void handle(const ParamEndMessage& message);
    void handle(const CallMessage& message);
    void handle(const SubscribeMessage& message);
    void handle(const UnsubscribeMessage& message);
    void handle(const FrameAckMessage& message);
    void handle(const UiSetMessage& message);
    void handle(const UiVisibleMessage& message);
    void handle(const MidiSendMessage& message);

    // Sends what `work` throws as the error of the call `req`.
    template <typename Work>
    void reportErrors(const std::optional<int32_t>& req, Work&& work);

    // The result as JSON.
    std::string call(const CallMessage& message);
    void sendResult(int32_t req, const std::string& value);
    // Answered when the files have been used.
    void callPreset(const CallMessage& message);
    void loadPreset(const std::vector<std::byte>& state);
    // Answered when the user has chosen.
    void chooseResource(const CallMessage& message);
    std::string useFile(const std::string& resource, const std::filesystem::path& file);

    size_t findParameter(const std::string& id) const;
    void beginEdit(size_t index);
    void endEdit(size_t index);
    void endEdits();
    void clearSubscriptions();

    void sendHello();
    void sendParameters();
    void sendResources();
    void sendTransport();
    void sendMidi();
    void sendFrame();
    void sendEvent(std::string_view name, const std::string& data);
    void sendError(const MessageError& error);
    std::string parameterJson(size_t index) const;
    std::string resourceJson(size_t index) const;

    Engine& engine;
    Session& session;
    Presets& presets;
    HostInfo host;
    const BridgeCallbacks callbacks;
    std::optional<AudioInfo> audio;  // Empty before the first activation.

    bool connected = false;
    uint64_t connection = 0;  // Goes up with every end, so that late answers do not reach the next page.
    bool visible = true;
    std::vector<ParameterStatus> parameters;
    std::vector<std::string> sentResources;
    std::set<std::string, std::less<>> streams;  // Subscribed.
    bool wantsTransport = false, wantsPosition = false, wantsMidi = false;
    std::optional<Transport> sentTransport;  // Empty until the first one after a subscription.
    int64_t lastFrame = 0, lastAnswered = 0;
    double sinceFrame = 0;  // Seconds.
    std::unique_ptr<FileDialog> dialog;  // While it is open.
};

}  // namespace react2ap
