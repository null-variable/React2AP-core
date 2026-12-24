#include "engine/session.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <string>

#include "rendering.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

namespace fs = std::filesystem;

// A folder that is gone after the test.
struct Folder {
    fs::path path = fs::temp_directory_path() / ("react2ap-session-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    Folder() { fs::create_directories(path); }
    ~Folder() {
        std::error_code error;
        fs::remove_all(path, error);
    }

    // A mono WAV file with one 16-bit sample, followed by `silence` bytes of zeros.
    fs::path wav(const std::string& name, int16_t sample, uint32_t silence = 0) const {
        std::string b = "RIFF";
        const auto put = [&](uint32_t value, int size) {
            for (int i = 0; i < size; ++i) b += static_cast<char>(value >> (8 * i) & 0xFF);
        };
        put(38 + silence, 4);
        b += "WAVEfmt ";
        put(16, 4), put(1, 2), put(1, 2), put(48000, 4), put(96000, 4), put(2, 2), put(16, 2);
        b += "data";
        put(2 + silence, 4);
        put(static_cast<uint16_t>(sample), 2);
        return text(name, b, b.size() + silence);
    }

    fs::path text(const std::string& name, const std::string& content, size_t size = 0) const {
        const auto file = path / fs::path(std::u8string(name.begin(), name.end()));
        std::ofstream(file, std::ios::binary).write(content.data(), static_cast<std::streamsize>(content.size()));
        if (size > content.size()) fs::resize_file(file, size);
        return file;
    }
};

Document convolver(const std::string& defaultPath = "null") {
    auto d = chain("convolution", R"("ir":{"resource":"room"},"normalize":{"const":false})", floatParam("level", "dB", "-60", "0"));
    d.nodes += "," + node("g", "gain", R"("db":{"param":"level"})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "g:in") + "," + edge("g:out", "output_main:in");
    d.resources = R"({"id":"room","kind":"impulse","default":)" + defaultPath + R"(,"userSelectable":true})";
    return d;
}

// What comes out for a constant 1, which is the sample in the file.
float level(Engine& engine) {
    engine.activate(48000, 512);
    const float out = run(engine, constant(4096, 1, 1), 512)[0][4000];
    engine.deactivate();
    return out;
}

std::vector<std::byte> bytesOf(const std::string& text) {
    const auto bytes = std::as_bytes(std::span(text));
    return {bytes.begin(), bytes.end()};
}

}  // namespace

TEST_CASE("a chosen file sounds and is saved with the project") {
    const Folder folder;
    const auto file = folder.wav("홀.wav", 16384);
    std::vector<std::byte> saved;
    {
        const auto engine = makeEngine(convolver());
        Session session(*engine, folder.path);
        CHECK(session.status(0) == ResourceStatus::empty);
        CHECK(!session.chooseFile("other", file));
        CHECK(session.chooseFile("room", file));
        CHECK(session.status(0) == ResourceStatus::loading);
        session.finishLoading();
        CHECK(session.status(0) == ResourceStatus::ready);
        CHECK(level(*engine) == doctest::Approx(0.5));
        CHECK(session.takeChange());
        CHECK(!session.takeChange());
        CHECK(session.setUi(R"({"tab":1})"));
        CHECK(!session.setUi("{"));
        engine->parameters().set(0, -20);
        saved = session.save().value();
        CHECK(session.save().value() == saved);
    }
    fs::remove(file);  // The project has to work without it.

    const auto engine = makeEngine(convolver());
    Session session(*engine, folder.path);
    std::string message;
    CHECK(session.restore(saved, message));
    session.finishLoading();
    CHECK(session.status(0) == ResourceStatus::ready);
    CHECK(!session.takeChange());  // Only a choice of the user counts.
    CHECK(session.resource(0).name == "홀.wav");
    CHECK(session.ui().find("tab") != std::string::npos);
    CHECK(level(*engine) == doctest::Approx(0.05));
    CHECK(session.save().value() == saved);
    // The same file again needs no loading.
    CHECK(session.restore(saved, message));
    CHECK(session.status(0) == ResourceStatus::ready);
    CHECK(session.resetResource("room"));
    CHECK(session.status(0) == ResourceStatus::empty);
    CHECK(level(*engine) == 0);
}

TEST_CASE("a wavetable file is loaded, saved and restored") {
    Document d;
    d.isInstrument = true;
    d.nodes = node("v", "voices", R"("subgraph":{"const":"body"})");
    d.edges = edge("input_keys:midiOut", "v:midiIn") + "," + edge("v:out", "output_main:in");
    d.subgraphs = subgraph("body", node("o", "wavetable", R"("table":{"resource":"waves"},"level":{"const":0})"),
                           edge("sub_in:midiOut", "o:midiIn") + "," + edge("o:out", "sub_out:in"));
    d.resources = R"({"id":"waves","kind":"wavetable","default":null,"userSelectable":true})";
    const auto loudness = [](Engine& engine) {
        engine.activate(48000, 4800);
        auto audio = constant(4800, 0, 0);
        const HostOutput output{{audio[0].data(), audio[1].data()}};
        const std::vector<MidiEvent> keys{midiAt(0, 0x90, 45, 127)};
        engine.process({{}, {&output, 1}, {}, 4800, 120, true, std::nullopt, keys});
        engine.deactivate();
        return *std::max_element(audio[0].begin(), audio[0].end());
    };

    const Folder folder;
    const auto file = folder.wav("waves.wav", 16384, 2 * 2047);  // One frame of 2048 samples.
    std::vector<std::byte> saved;
    {
        const auto engine = makeEngine(d);
        Session session(*engine, folder.path);
        CHECK(loudness(*engine) == 0);
        CHECK(session.chooseFile("waves", file));
        session.finishLoading();
        CHECK(session.status(0) == ResourceStatus::ready);
        CHECK(loudness(*engine) > 0.01f);
        saved = session.save().value();

        session.chooseFile("waves", folder.wav("short.wav", 16384));
        session.finishLoading();
        CHECK(session.status(0) == ResourceStatus::failed);
        CHECK(session.problem(0) == "The file is shorter than one frame of 2048 samples");
        CHECK(loudness(*engine) == 0);
    }
    fs::remove(file);

    const auto engine = makeEngine(d);
    Session session(*engine, folder.path);
    std::string message;
    CHECK(session.restore(saved, message));
    session.finishLoading();
    CHECK(session.status(0) == ResourceStatus::ready);
    CHECK(loudness(*engine) > 0.01f);
    CHECK(session.resetResource("waves"));
    CHECK(loudness(*engine) == 0);
}

TEST_CASE("a sample file is loaded, saved and restored") {
    Document d;
    d.isInstrument = true;
    d.nodes = node("v", "voices", R"("subgraph":{"const":"body"})");
    d.edges = edge("input_keys:midiOut", "v:midiIn") + "," + edge("v:out", "output_main:in");
    d.subgraphs = subgraph("body", node("o", "sampler", R"("zone1Sample":{"resource":"kick"},"level":{"const":0})"),
                           edge("sub_in:midiOut", "o:midiIn") + "," + edge("o:out", "sub_out:in"));
    d.resources = R"({"id":"kick","kind":"sample","default":null,"userSelectable":true})";
    // The file starts with its only sample that is not 0.
    const auto firstSample = [](Engine& engine) {
        engine.activate(48000, 512);
        auto audio = constant(512, 0, 0);
        const HostOutput output{{audio[0].data(), audio[1].data()}};
        const std::vector<MidiEvent> keys{midiAt(0, 0x90, 60, 127)};
        engine.process({{}, {&output, 1}, {}, 512, 120, true, std::nullopt, keys});
        engine.deactivate();
        return audio[0][0];
    };

    const Folder folder;
    const auto file = folder.wav("kick.wav", 16384, 2000);
    std::vector<std::byte> saved;
    {
        const auto engine = makeEngine(d);
        Session session(*engine, folder.path);
        CHECK(firstSample(*engine) == 0);
        CHECK(session.chooseFile("kick", file));
        session.finishLoading();
        CHECK(session.status(0) == ResourceStatus::ready);
        CHECK(firstSample(*engine) == doctest::Approx(0.5));
        saved = session.save().value();
    }
    fs::remove(file);

    const auto engine = makeEngine(d);
    Session session(*engine, folder.path);
    std::string message;
    CHECK(session.restore(saved, message));
    session.finishLoading();
    CHECK(session.status(0) == ResourceStatus::ready);
    CHECK(firstSample(*engine) == doctest::Approx(0.5));
    CHECK(session.resetResource("kick"));
    CHECK(firstSample(*engine) == 0);
}

TEST_CASE("the last chosen file wins") {
    const Folder folder;
    const auto first = folder.wav("a.wav", 16384), second = folder.wav("b.wav", 8192);
    const auto engine = makeEngine(convolver());
    Session session(*engine, folder.path);
    for (int i = 0; i < 20; ++i) {
        session.chooseFile("room", first);
        session.chooseFile("room", second);
        if (i % 2) session.update();
    }
    session.finishLoading();
    CHECK(session.resource(0).name == "b.wav");
    CHECK(level(*engine) == doctest::Approx(0.25));
    session.chooseFile("room", first);
    session.resetResource("room");
    session.finishLoading();
    CHECK(session.status(0) == ResourceStatus::empty);
    CHECK(level(*engine) == 0);
}

TEST_CASE("files that cannot be used are reported") {
    const Folder folder;
    const auto engine = makeEngine(convolver());
    Session session(*engine, folder.path);
    session.chooseFile("room", folder.path / "gone.wav");
    session.finishLoading();
    CHECK(session.status(0) == ResourceStatus::missing);
    session.chooseFile("room", folder.text("text.wav", "only some text"));
    session.finishLoading();
    CHECK(session.status(0) == ResourceStatus::failed);
    CHECK(session.problem(0) == "Not a WAV, AIFF or FLAC file");
}

TEST_CASE("default resources come from the bundle") {
    const Folder folder;
    folder.wav("default.wav", 16384);
    const auto engine = makeEngine(convolver(R"("default.wav")"));
    Session session(*engine, folder.path);
    session.finishLoading();
    CHECK(session.status(0) == ResourceStatus::ready);
    CHECK(level(*engine) == doctest::Approx(0.5));
    CHECK(session.save().value().size() < 1000);
}

TEST_CASE("a preset with the same files does not load them again") {
    const Folder folder;
    folder.wav("default.wav", 16384);
    const auto engine = makeEngine(convolver(R"("default.wav")"));
    Session session(*engine, folder.path);
    session.finishLoading();
    REQUIRE(session.status(0) == ResourceStatus::ready);
    const auto preset = session.savePreset();
    REQUIRE(preset);
    std::string message;
    CHECK(session.loadPreset(*preset, message));
    CHECK(session.status(0) == ResourceStatus::ready);
}

TEST_CASE("large files are saved as a path") {
    const Folder folder;
    const auto file = folder.wav("big.wav", 16384, static_cast<uint32_t>(maxEmbeddedFile));
    const auto engine = makeEngine(convolver());
    Session session(*engine, folder.path);
    session.chooseFile("room", file);
    session.finishLoading();
    CHECK(session.status(0) == ResourceStatus::ready);
    CHECK(session.resource(0).source == ResourceSource::path);
    const auto saved = session.save().value();
    CHECK(saved.size() < 2000);

    fs::remove(file);
    const auto other = makeEngine(convolver());
    Session later(*other, folder.path);
    std::string message;
    CHECK(later.restore(saved, message));
    later.finishLoading();
    CHECK(later.status(0) == ResourceStatus::missing);
    CHECK(later.save().value() == saved);
}

TEST_CASE("a state that cannot be read is kept until something changes") {
    const Folder folder;
    const auto engine = makeEngine(convolver());
    Session session(*engine, folder.path);
    engine->parameters().set(0, -20);
    const auto broken = bytesOf("something else");
    std::string message;
    CHECK(!session.restore(broken, message));
    CHECK(!message.empty());
    CHECK(engine->parameters().get(0) == 0);
    CHECK(session.save().value() == broken);
    engine->parameters().set(0, -6);
    const auto saved = session.save().value();
    CHECK(saved != broken);
    CHECK(session.restore(saved, message));
    CHECK(engine->parameters().get(0) == -6);
}
