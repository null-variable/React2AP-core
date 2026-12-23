// The messages the screen sends, checked for their shape. Whether an id exists is up to the bridge.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "engine/json.h"

namespace react2ap {

inline constexpr int protocolMajor = 1;
inline constexpr const char* protocolVersion = "1.0";
inline constexpr size_t maxMessageSize = 1024 * 1024;
inline constexpr size_t maxUiSize = 256 * 1024;

// As JSON has it: the parameter decides which of them fits.
using MessageValue = std::variant<bool, double, std::string>;

// A short MIDI message in a list of them.
struct TimedMidi {
    double seconds = 0;  // After the first one of the list.
    std::array<uint8_t, 3> bytes{};
};

struct ReadyMessage { std::string sdk; };
struct ParamBeginMessage { std::string id; };
struct ParamSetMessage { std::string id; MessageValue value; };
struct ParamEndMessage { std::string id; };
struct CallMessage {
    int32_t req = 0;
    std::string method;
    choc::value::Value args;  // An object.
};
struct SubscribeMessage { std::string topic; };
struct UnsubscribeMessage { std::string topic; };
struct FrameAckMessage { int64_t seq = 0; };
struct UiSetMessage { std::string data; };  // JSON text of an object.
struct UiVisibleMessage { bool visible = true; };
struct MidiSendMessage { std::vector<TimedMidi> events; };

using Message = std::variant<ReadyMessage, ParamBeginMessage, ParamSetMessage, ParamEndMessage, CallMessage,
                             SubscribeMessage, UnsubscribeMessage, FrameAckMessage, UiSetMessage, UiVisibleMessage,
                             MidiSendMessage>;

struct MessageError {
    std::string code;     // "E_MALFORMED", ...
    std::string message;  // For developers.
    std::optional<int32_t> req;
};

// Never throws on bad input.
std::variant<Message, MessageError> parseMessage(std::string_view text);

// Empty for anything but a boolean, a finite number or a string.
std::optional<MessageValue> toMessageValue(const choc::value::ValueView& value);
// From [seconds, status, data 1, data 2]. Empty, with the reason in `problem`, for anything else.
std::optional<TimedMidi> toTimedMidi(const choc::value::ValueView& value, std::string& problem);

}  // namespace react2ap
