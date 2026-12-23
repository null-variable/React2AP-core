#include <sys/wait.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

#include "apps/runner/render.h"
#include "clap_host.h"
#include "platform/files.h"
#include "rendering.h"
#include "resources/impulse.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

namespace fs = std::filesystem;

struct JobFolder {
    fs::path path = fs::temp_directory_path() / ("react2ap-runner-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    explicit JobFolder(const std::string& graph = leveled().json()) {
        fs::create_directories(path);
        write("graph.json", graph);
    }
    ~JobFolder() {
        std::error_code error;
        fs::remove_all(path, error);
    }

    fs::path write(const std::string& name, const std::string& content) const {
        std::ofstream(path / name, std::ios::binary) << content;
        return path / name;
    }
    // `fields` starts with the input.
    fs::path job(const std::string& fields) const {
        return write("job.json", R"({"graph":"graph.json","output":"out.wav","input":)" + fields + "}");
    }

    Rendering rendered(const std::string& fields) const {
        std::vector<GraphError> errors;
        const auto read = readJob(job(fields), errors);
        auto result = read ? react2ap::render(*read, errors) : std::nullopt;
        for (const auto& e : errors) MESSAGE(e.code << " " << e.path << " " << e.message);
        REQUIRE(result);
        return std::move(*result);
    }
    // The code and place of the first error.
    std::string problem(const std::string& fields) const {
        std::vector<GraphError> errors;
        const auto read = readJob(job(fields), errors);
        if (read) CHECK(!react2ap::render(*read, errors));
        REQUIRE(!errors.empty());
        return errors[0].code + " " + errors[0].path;
    }
};

const std::string sineInput = R"({"signal":"sine","seconds":1,"level":0})";

float peakBetween(const Rendering& r, size_t from, size_t to) {
    float peak = 0;
    for (size_t i = from; i < to; ++i) peak = std::max(peak, std::fabs(r.channels[0][i]));
    return peak;
}

}  // namespace

TEST_CASE("the runner renders a test signal and measures it") {
    const JobFolder folder;
    const auto result = folder.rendered(sineInput + R"(,"parameters":{"level":-6})");
    CHECK(result.channels.size() == 2);
    CHECK(result.channels[0].size() == 48000);
    CHECK(result.latency == 0);
    CHECK(result.peakDb == doctest::Approx(-6).epsilon(0.001));
    CHECK(result.rmsDb == doctest::Approx(-9.01).epsilon(0.001));
    CHECK(std::fabs(result.lufs + 6) < 0.1);  // A sine at 1 kHz on both channels.

    const auto silent = folder.rendered(R"({"signal":"silence","seconds":1})");
    CHECK(silent.peakDb == -200);
    CHECK(silent.rmsDb == -200);
    CHECK(silent.lufs == -200);
}

TEST_CASE("the runner automates parameters the same way for every block size") {
    const JobFolder folder;
    const auto withBlocks = [&](int size) {
        return folder.rendered(sineInput + R"(,"automation":{"level":[[0,-12],[1,0]]},"blockSize":)" + std::to_string(size));
    };
    const auto result = withBlocks(512);
    CHECK(peakBetween(result, 0, 480) == doctest::Approx(0.251).epsilon(0.03));
    CHECK(peakBetween(result, 23952, 24048) == doctest::Approx(0.501).epsilon(0.05));  // Straight in dB.
    for (const int size : {1, 37, 4096}) {
        CAPTURE(size);
        const auto other = withBlocks(size);
        CHECK(largestDifference({other.channels[0], other.channels[1]}, {result.channels[0], result.channels[1]}) <= 1e-5f);
    }
}

TEST_CASE("the runner reads sound files and writes its result") {
    const JobFolder folder;
    auto sound = folder.rendered(sineInput);
    REQUIRE(writeWav(folder.path / "in.wav", sound));
    const auto same = folder.rendered(R"("in.wav")");
    CHECK(same.channels == sound.channels);

    const auto resampled = folder.rendered(R"("in.wav","sampleRate":96000)");
    CHECK(resampled.channels[0].size() == 96000);
    CHECK(peakBetween(resampled, 20000, 76000) == doctest::Approx(1).epsilon(0.01));

    std::string message;
    const auto written = decodeImpulse(readBytes(folder.path / "in.wav").value(), message);
    REQUIRE(written);
    CHECK(written->sampleRate == 48000);
    CHECK(written->channels == sound.channels);
}

TEST_CASE("the runner uses resource files") {
    auto d = chain("convolution", R"("ir":{"resource":"room"},"normalize":{"const":false})");
    d.resources = R"({"id":"room","kind":"impulse","default":null,"userSelectable":true})";
    const JobFolder folder(d.json());
    Rendering room;
    room.channels = {{0.5f}};
    REQUIRE(writeWav(folder.path / "room.wav", room));
    CHECK(folder.rendered(sineInput).peakDb == -200);
    CHECK(folder.rendered(sineInput + R"(,"resources":{"room":"room.wav"})").peakDb == doctest::Approx(-6.02).epsilon(0.01));
    CHECK(folder.problem(sineInput + R"(,"resources":{"room":"gone.wav"})") == "E_IO resources.room");
    CHECK(folder.problem(sineInput + R"(,"resources":{"hall":"room.wav"})") == "E_BAD_JOB resources.hall");
}

TEST_CASE("the runner passes MIDI on") {
    const JobFolder folder(midiThrough());
    const auto notes = [](int count) {
        std::string list;
        for (int i = 0; i < count; ++i) list += std::string(i ? "," : "") + "[0.1,144,60,100]";
        return sineInput + R"(,"midi":[)" + list + "]";
    };
    CHECK(folder.rendered(notes(1024)).channels[0].size() == 48000);
    CHECK(folder.problem(notes(1025)) == "E_TOO_LARGE midi");
    CHECK(JobFolder().problem(notes(1)) == "E_BAD_JOB midi");
}

TEST_CASE("the runner saves and loads states") {
    const JobFolder folder;
    const auto saved = folder.rendered(sineInput + R"(,"parameters":{"level":-20},"saveState":"state")");
    CHECK(saved.peakDb == doctest::Approx(-20).epsilon(0.001));
    CHECK(folder.rendered(sineInput + R"(,"state":"state")").channels == saved.channels);
    // The job's own parameters come after the state.
    CHECK(folder.rendered(sineInput + R"(,"state":"state","parameters":{"level":-6})").peakDb ==
          doctest::Approx(-6).epsilon(0.001));

    CHECK(folder.problem(sineInput + R"(,"state":"gone")") == "E_IO state");
    CHECK(folder.problem(sineInput + R"(,"state":"graph.json")") == "E_BAD_JOB state");
    CHECK(folder.problem(sineInput + R"(,"saveState":"gone/state")") == "E_IO saveState");
}

TEST_CASE("the runner loads states of earlier versions") {
    auto d = leveled();
    const auto earlier = replaceAll(replaceAll(d.json(), R"("level")", R"("volume")"), R"("version":"1.0.0")", R"("version":"0.9.0")");
    const JobFolder folder(earlier);
    const auto saved = folder.rendered(sineInput + R"(,"parameters":{"volume":-20},"saveState":"state")");
    d.migrations = R"({"before":"1.0.0","rename":{"volume":"level"}})";
    folder.write("graph.json", d.json());
    CHECK(folder.rendered(sineInput + R"(,"state":"state")").channels == saved.channels);
}

TEST_CASE("the runner reports the tail") {
    const JobFolder late(chain("delaySamples", R"("samples":{"const":100})").json());
    CHECK(late.rendered(sineInput).tail == 100);
    const JobFolder endless(chain("reverb", R"("freeze":{"const":true})").json());
    CHECK(!endless.rendered(sineInput).tail);
}

TEST_CASE("the runner bypasses the plugin") {
    const JobFolder folder;
    const auto input = folder.rendered(sineInput);
    CHECK(folder.rendered(sineInput + R"(,"parameters":{"level":-20,"bypass":true})").channels == input.channels);
}

TEST_CASE("the runner says what is wrong with a job") {
    const JobFolder folder;
    CHECK(folder.problem("5") == "E_BAD_JOB input");
    CHECK(folder.problem(R"({"signal":"square","seconds":1})") == "E_BAD_JOB input.signal");
    CHECK(folder.problem(R"({"signal":"sine"})") == "E_BAD_JOB input.seconds");
    CHECK(folder.problem(R"("gone.wav")") == "E_IO input");
    CHECK(folder.problem(sineInput + R"(,"volume":1)") == "E_BAD_JOB volume");
    CHECK(folder.problem(sineInput + R"(,"blockSize":1.5)") == "E_BAD_JOB blockSize");
    CHECK(folder.problem(sineInput + R"(,"parameters":{"other":1})") == "E_UNKNOWN_PARAM parameters.other");
    CHECK(folder.problem(sineInput + R"(,"parameters":{"level":true})") == "E_BAD_JOB parameters.level");
    CHECK(folder.problem(sineInput + R"(,"parameters":{"level":1})") == "E_BAD_JOB parameters.level");
    CHECK(folder.problem(sineInput + R"(,"parameters":{"mode":"cold"})") == "E_BAD_JOB parameters.mode");
    CHECK(folder.problem(sineInput + R"(,"automation":{"level":[[1,0],[0,0]]})") == "E_BAD_JOB automation.level[1]");
    folder.write("graph.json", "{");
    CHECK(!folder.problem(sineInput).empty());
}

TEST_CASE("the runner program reports with JSON and exit codes") {
    const JobFolder folder;
    const auto start = [&](const std::string& arguments) {
        const auto command = "\"" REACT2AP_RUNNER_BINARY "\" " + arguments + " > \"" + (folder.path / "said").string() + "\"";
        const int status = std::system(command.c_str());
        REQUIRE(WIFEXITED(status));
        return WEXITSTATUS(status);
    };
    const auto said = [&] {
        std::ifstream in(folder.path / "said", std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    CHECK(start("\"" + folder.job(sineInput).string() + "\"") == 0);
    CHECK(said().starts_with(R"({"sampleRate":48000,"channels":2,"frames":48000,"latency":0,"tail":0,"peakDb":)"));
    CHECK(fs::file_size(folder.path / "out.wav") > 48000 * 2 * 4);
    CHECK(start("\"" + folder.job("5").string() + "\"") == 1);
    CHECK(said().starts_with(R"({"errors":[{"code":"E_BAD_JOB","path":"input")"));
    CHECK(start("") == 2);
}
