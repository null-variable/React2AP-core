#include "bridge/message.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <utility>

namespace react2ap {
namespace {

using choc::value::ValueView;

// Also takes 7.0, which JSON does not tell apart from 7.
std::optional<int64_t> toInteger(const ValueView& value) {
    if (value.isInt()) return value.getWithDefault<int64_t>(0);
    if (!value.isFloat()) return {};
    const double number = value.getWithDefault<double>(0);
    constexpr double limit = 9007199254740992;  // 2^53, up to which doubles hold every integer.
    if (!(std::abs(number) <= limit) || number != std::trunc(number)) return {};
    return static_cast<int64_t>(number);
}

std::optional<int32_t> toRequest(const ValueView& value) {
    const auto number = toInteger(value);
    if (!number || *number < 1 || *number > std::numeric_limits<int32_t>::max()) return {};
    return static_cast<int32_t>(*number);
}

// The number before the dot of "1.0". Empty when the text is not a version.
std::optional<int> majorOf(std::string_view version) {
    const auto dot = version.find('.');
    if (dot == std::string_view::npos) return {};
    const auto toNumber = [](std::string_view digits) -> std::optional<int> {
        int number = 0;
        const auto* end = digits.data() + digits.size();
        const auto result = std::from_chars(digits.data(), end, number);
        if (digits.empty() || digits[0] == '-' || result.ec != std::errc() || result.ptr != end) return {};
        return number;
    };
    return toNumber(version.substr(dot + 1)) ? toNumber(version.substr(0, dot)) : std::nullopt;
}

struct Problem {
    std::string code, message;
};

[[noreturn]] void malformed(std::string message) { throw Problem{"E_MALFORMED", std::move(message)}; }

class Fields {
public:
    explicit Fields(const ValueView& newObject) : object(newObject) {}

    // Every field but v and t has to be one of these.
    void allow(std::initializer_list<std::string_view> names) const {
        for (uint32_t i = 0; i < object.size(); ++i) {
            const std::string_view name = object.getObjectMemberAt(i).name;
            if (name != "v" && name != "t" && std::find(names.begin(), names.end(), name) == names.end())
                malformed("Unknown field '" + std::string(name) + "'");
        }
    }

    ValueView get(const char* name) const {
        if (!object.hasObjectMember(name)) malformed(std::string("Missing field '") + name + "'");
        return object[name];
    }

    std::string text(const char* name) const {
        const auto value = get(name);
        if (!value.isString()) malformed(std::string("'") + name + "' has to be a string");
        return std::string(value.getString());
    }

private:
    const ValueView& object;
};

TimedMidi readMidi(const ValueView& value) {
    std::string problem;
    const auto event = toTimedMidi(value, problem);
    if (!event) malformed(std::move(problem));
    return *event;
}

Message readMessage(const ValueView& root) {
    const Fields fields(root);
    const auto version = toInteger(fields.get("v"));
    if (!version) malformed("'v' has to be an integer");
    const auto type = fields.text("t");
    const auto otherProtocol = [](const std::string& found) {
        throw Problem{"E_PROTOCOL", std::string("The engine speaks protocol ") + protocolVersion + ", the screen " + found};
    };
    if (*version != protocolMajor) {
        if (type == "ready") otherProtocol(std::to_string(*version));
        malformed("'v' has to be " + std::to_string(protocolMajor));
    }

    if (type == "ready") {
        // Before the other fields, which another version may have changed.
        const auto protocol = fields.text("protocol");
        const auto major = majorOf(protocol);
        if (!major) malformed("'protocol' has to be a version such as \"1.0\"");
        if (*major != protocolMajor) otherProtocol(protocol);
        fields.allow({"protocol", "sdk"});
        return ReadyMessage{fields.text("sdk")};
    }
    if (type == "param.begin") {
        fields.allow({"id"});
        return ParamBeginMessage{fields.text("id")};
    }
    if (type == "param.set") {
        fields.allow({"id", "value"});
        auto value = toMessageValue(fields.get("value"));
        if (!value) malformed("'value' has to be a number, a boolean or a string");
        return ParamSetMessage{fields.text("id"), std::move(*value)};
    }
    if (type == "param.end") {
        fields.allow({"id"});
        return ParamEndMessage{fields.text("id")};
    }
    if (type == "call") {
        fields.allow({"req", "method", "args"});
        const auto req = toRequest(fields.get("req"));
        if (!req) malformed("'req' has to be an integer from 1 to 2147483647");
        const auto args = fields.get("args");
        if (!args.isObject()) malformed("'args' has to be an object");
        return CallMessage{*req, fields.text("method"), choc::value::Value(args)};
    }
    if (type == "subscribe") {
        fields.allow({"topic"});
        return SubscribeMessage{fields.text("topic")};
    }
    if (type == "unsubscribe") {
        fields.allow({"topic"});
        return UnsubscribeMessage{fields.text("topic")};
    }
    if (type == "frame.ack") {
        fields.allow({"seq"});
        const auto seq = toInteger(fields.get("seq"));
        if (!seq || *seq < 1) malformed("'seq' has to be a positive integer");
        return FrameAckMessage{*seq};
    }
    if (type == "ui.set") {
        fields.allow({"data"});
        const auto data = fields.get("data");
        if (!data.isObject()) malformed("'data' has to be an object");
        auto text = choc::json::toString(data);
        if (text.size() > maxUiSize) throw Problem{"E_TOO_LARGE", "The screen's state is larger than 256 KB"};
        return UiSetMessage{std::move(text)};
    }
    if (type == "ui.visible") {
        fields.allow({"visible"});
        const auto visible = fields.get("visible");
        if (!visible.isBool()) malformed("'visible' has to be a boolean");
        return UiVisibleMessage{visible.getBool()};
    }
    if (type == "midi.send") {
        fields.allow({"events"});
        const auto events = fields.get("events");
        if (!events.isArray()) malformed("'events' has to be an array");
        MidiSendMessage message;
        message.events.reserve(events.size());
        for (uint32_t i = 0; i < events.size(); ++i) message.events.push_back(readMidi(events[i]));
        return message;
    }
    throw Problem{"E_UNKNOWN_TYPE", "Unknown message type '" + type + "'"};
}

}  // namespace

std::optional<MessageValue> toMessageValue(const ValueView& value) {
    if (value.isBool()) return value.getBool();
    if (value.isString()) return std::string(value.getString());
    if (!value.isInt() && !value.isFloat()) return {};
    const double number = value.getWithDefault<double>(0);
    if (!std::isfinite(number)) return {};
    return number;
}

std::optional<TimedMidi> toTimedMidi(const ValueView& value, std::string& problem) {
    const auto refuse = [&](const char* reason) {
        problem = reason;
        return std::nullopt;
    };
    if (!value.isArray() || value.size() != 4) return refuse("A MIDI event has to be [seconds, status, data 1, data 2]");
    const auto time = value[0];
    const double seconds = time.isInt() || time.isFloat() ? time.getWithDefault<double>(0) : -1;
    if (!std::isfinite(seconds) || seconds < 0) return refuse("The time of a MIDI event has to be 0 or more seconds");
    TimedMidi event{seconds, {}};
    for (uint32_t i = 0; i < 3; ++i) {
        const int64_t least = i == 0 ? 128 : 0;
        const auto byte = toInteger(value[i + 1]);
        if (!byte || *byte < least || *byte > least + 127)
            return refuse("The status of a MIDI event has to be 128 to 255, its data 0 to 127");
        event.bytes[i] = static_cast<uint8_t>(*byte);
    }
    return event;
}

std::variant<Message, MessageError> parseMessage(std::string_view text) {
    if (text.size() > maxMessageSize) return MessageError{"E_TOO_LARGE", "The message is larger than 1 MB", {}};
    std::string message;
    const auto root = parseJson(text, message);
    if (!root) return MessageError{"E_MALFORMED", message, {}};
    if (!root->isObject()) return MessageError{"E_MALFORMED", "A message has to be an object", {}};
    try {
        return readMessage(*root);
    } catch (const Problem& problem) {
        // These two never carry a number.
        const bool numbered = problem.code != "E_PROTOCOL" && problem.code != "E_UNKNOWN_TYPE";
        return MessageError{problem.code, problem.message,
                            numbered && root->hasObjectMember("req") ? toRequest((*root)["req"]) : std::nullopt};
    }
}

}  // namespace react2ap
