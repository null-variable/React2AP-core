// Builds graph.json documents for tests.
#pragma once

#include <string>

#include "engine/graph.h"

namespace react2ap::test {

inline std::string node(const std::string& id, const std::string& type, const std::string& settings = "") {
    return R"({"id":")" + id + R"(","type":")" + type + R"(","version":1,"bypass":null,"settings":{)" + settings + "}}";
}

inline std::string edge(const std::string& from, const std::string& to) {
    return R"({"from":")" + from + R"(","to":")" + to + R"("})";
}

inline std::string subgraph(const std::string& id, const std::string& nodes, const std::string& edges) {
    return R"({"id":")" + id + R"(","nodes":[)" + nodes + R"(],"edges":[)" + edges + "]}";
}

inline std::string floatParam(const std::string& id, const std::string& unit, const std::string& min, const std::string& max) {
    return R"({"id":")" + id + R"(","hostId":)" + std::to_string(hashHostId(id)) +
           R"(,"type":"float","name":"P","group":null,"unit":")" + unit + R"(","min":)" + min + R"(,"max":)" + max +
           R"(,"default":)" + max +
           R"(,"scale":{"kind":"linear"},"step":null,"smoothingMs":20,"automatable":true,"flags":[]})";
}

inline std::string boolParam(const std::string& id, bool automatable) {
    return R"({"id":")" + id + R"(","hostId":)" + std::to_string(hashHostId(id)) +
           R"(,"type":"bool","name":"P","group":null,"default":false,"automatable":)" +
           (automatable ? "true" : "false") + R"(,"flags":[]})";
}

inline std::string choiceParam(const std::string& id, const std::string& options, const std::string& defaultOption) {
    return R"({"id":")" + id + R"(","hostId":)" + std::to_string(hashHostId(id)) +
           R"(,"type":"choice","name":"P","group":null,"default":")" + defaultOption + R"(","options":[)" + options +
           R"(],"automatable":true,"flags":[]})";
}

// An effect with a stereo input and output, an instrument with keys and a stereo output, or a MIDI plugin
// with keys in and out. The bus nodes are added to `nodes`.
struct Document {
    std::string parameters, nodes, edges, resources, subgraphs, streams, migrations;
    std::string version = "1.0";
    bool hasKeys = false;  // Adds a MIDI input with the node input_keys.
    bool isInstrument = false;  // Has the MIDI input, but no audio input.
    bool isMidi = false;  // Has the MIDI input and the node output_keys, but no audio.

    std::string json() const {
        const bool takesMidi = hasKeys || isInstrument || isMidi;
        const auto busNodes = (isInstrument || isMidi ? "" : node("input_main", "busIn", R"("bus":{"const":"main"})") + ",") +
                              (isMidi ? node("output_keys", "busOut", R"("bus":{"const":"keys"})")
                                      : node("output_main", "busOut", R"("bus":{"const":"main"})")) +
                              (takesMidi ? "," + node("input_keys", "busIn", R"("bus":{"const":"keys"})") : "");
        const std::string audioIn =
            isInstrument || isMidi ? "" : R"({"id":"main","direction":"in","kind":"audio","channels":2,"main":true},)";
        const std::string out = isMidi ? R"({"id":"keys","direction":"out","kind":"midi","main":false})"
                                       : R"({"id":"main","direction":"out","kind":"audio","channels":2,"main":true})";
        const std::string keys = takesMidi ? R"(,{"id":"keys","direction":"in","kind":"midi","main":false})" : "";
        return R"({"irVersion":")" + version + R"(","plugin":{"id":"com.vendor.myfilter","name":"My Filter",
            "vendor":"Vendor","version":"1.0.0","kind":")" + (isInstrument ? "instrument" : isMidi ? "midi" : "effect") + R"(","sdkVersion":"1.0.0","formats":{
            "clap":{"id":"com.vendor.myfilter"},"vst3":{"classId":"7B289353544C56E9BFDF9C160A2BDA5A"},
            "au":{"type":")" + (isInstrument ? "aumu" : isMidi ? "aumi" : hasKeys ? "aumf" : "aufx") + R"(","subtype":"Mfl1","manufacturer":"Vndr"}},
            "ui":{"width":640,"height":400,"resizable":true,"aspectRatio":null}},
            "buses":[)" + audioIn + R"(
            )" + out + keys + R"(],
            "parameters":[)" + parameters + R"(],"graph":{"nodes":[)" + busNodes + (nodes.empty() ? "" : ",") + nodes +
               R"(],"edges":[)" + edges + R"(],"resources":[)" + resources + R"(]},"subgraphs":[)" + subgraphs +
               R"(],"streams":[)" + streams + R"(],"migrations":[)" + migrations + "]}";
    }
};

inline std::string replaceAll(std::string text, const std::string& from, const std::string& to) {
    for (size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size())
        text.replace(at, from.size(), to);
    return text;
}

}  // namespace react2ap::test
