// Loads the built bundle and drives it through AudioToolbox, as hosts do.
#include <AudioToolbox/AudioToolbox.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "clap_host.h"
#include "doctest/doctest.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

class AuHost {
public:
    explicit AuHost(const std::string& graphJson) {
        const auto built = fs::path(REACT2AP_AUV2_BINARY).parent_path().parent_path().parent_path();
        folder = fs::temp_directory_path() / ("react2ap-auv2-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
        const auto path = folder / built.filename();
        fs::create_directories(folder);
        fs::copy(built, path, fs::copy_options::recursive);
        fs::create_directories(path / "Contents" / "Resources");
        std::ofstream(path / "Contents" / "Resources" / "graph.json", std::ios::binary) << graphJson;

        // Never unloaded, because the registration below lasts as long as the process.
        void* library = dlopen((path / "Contents" / "MacOS" / "React2AP").c_str(), RTLD_LOCAL | RTLD_NOW);
        REQUIRE_MESSAGE(library, dlerror());
        const auto factory = reinterpret_cast<AudioComponentFactoryFunction>(dlsym(library, "React2APAudioUnitFactory"));
        REQUIRE(factory);
        static OSType subtype = 'Tst0';
        const AudioComponentDescription description{kAudioUnitType_Effect, subtype++, 'Vndr', 0, 0};
        const auto component = AudioComponentRegister(&description, CFSTR("Vendor: Test"), 1, factory);
        REQUIRE(component);
        opened = AudioComponentInstanceNew(component, &unit);
    }

    ~AuHost() {
        if (unit) AudioComponentInstanceDispose(unit);
        std::error_code ignored;
        fs::remove_all(folder, ignored);
    }

    void activate(UInt32 maxFrames = 512) {
        AudioStreamBasicDescription format{48000, kAudioFormatLinearPCM,
                                           kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved,
                                           4, 1, 4, 2, 32, 0};
        for (const auto scope : {kAudioUnitScope_Input, kAudioUnitScope_Output})
            REQUIRE(AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, scope, 0, &format, sizeof format) == noErr);
        REQUIRE(AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFrames,
                                     sizeof maxFrames) == noErr);
        const AURenderCallbackStruct callback{
            [](void* context, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32 frames, AudioBufferList* list) {
                for (UInt32 i = 0; i < list->mNumberBuffers; ++i)
                    std::fill_n(static_cast<float*>(list->mBuffers[i].mData), frames, *static_cast<float*>(context));
                return OSStatus{noErr};
            },
            &level};
        REQUIRE(AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback,
                                     sizeof callback) == noErr);
        REQUIRE(AudioUnitInitialize(unit) == noErr);
    }

    // The left channel for a constant input, in one buffer.
    std::vector<float> run(float input, UInt32 frames, const std::vector<ParamChange>& changes = {}) {
        level = input;
        for (const auto& change : changes) {
            AudioUnitParameterEvent event{};
            event.scope = kAudioUnitScope_Global;
            event.parameter = hashHostId(change.id);
            event.eventType = kParameterEvent_Immediate;
            event.eventValues.immediate = {change.time, static_cast<AudioUnitParameterValue>(change.value)};
            REQUIRE(AudioUnitScheduleParameters(unit, &event, 1) == noErr);
        }
        std::vector<float> left(frames, 9), right(frames, 9);
        struct {
            AudioBufferList list;
            AudioBuffer second;
        } buffers{};
        const UInt32 bytes = frames * sizeof(float);
        buffers.list.mNumberBuffers = 2;
        buffers.list.mBuffers[0] = {1, bytes, left.data()};
        buffers.second = {1, bytes, right.data()};
        AudioTimeStamp time{};
        time.mFlags = kAudioTimeStampSampleTimeValid;
        AudioUnitRenderActionFlags flags = 0;
        REQUIRE(AudioUnitRender(unit, &flags, &time, 0, frames, &buffers.list) == noErr);
        const auto* out = static_cast<const float*>(buffers.list.mBuffers[0].mData);
        return {out, out + frames};
    }

    // The bytes under the key of the plugin.
    std::string save() const {
        CFDictionaryRef state = nullptr;
        UInt32 size = sizeof state;
        REQUIRE(AudioUnitGetProperty(unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state, &size) == noErr);
        CHECK(!CFDictionaryContainsKey(state, CFSTR(kAUPresetDataKey)));
        const auto data = static_cast<CFDataRef>(CFDictionaryGetValue(state, CFSTR("react2ap")));
        REQUIRE(data);
        std::string bytes(reinterpret_cast<const char*>(CFDataGetBytePtr(data)), static_cast<size_t>(CFDataGetLength(data)));
        CFRelease(state);
        return bytes;
    }

    // Puts the bytes into the dictionary of this plugin, under `key`.
    OSStatus load(const std::string& bytes, CFStringRef key = CFSTR("react2ap")) const {
        CFDictionaryRef own = nullptr;
        UInt32 size = sizeof own;
        REQUIRE(AudioUnitGetProperty(unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &own, &size) == noErr);
        const auto state = CFDictionaryCreateMutableCopy(nullptr, 0, own);
        const auto data = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(bytes.data()), static_cast<CFIndex>(bytes.size()));
        CFDictionaryRemoveValue(state, CFSTR("react2ap"));
        CFDictionarySetValue(state, key, data);
        const auto status = AudioUnitSetProperty(unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state, sizeof state);
        CFRelease(data);
        CFRelease(state);
        CFRelease(own);
        return status;
    }

    float value(const std::string& id) const {
        AudioUnitParameterValue result = -1;
        CHECK(AudioUnitGetParameter(unit, hashHostId(id), kAudioUnitScope_Global, 0, &result) == noErr);
        return result;
    }

    AudioUnit unit = nullptr;
    OSStatus opened = noErr;

private:
    fs::path folder;
    float level = 0;
};

}  // namespace

TEST_CASE("the auv2 plugin sounds like the clap plugin") {
    const std::vector<ParamChange> changes{{100, "level", 0.5}};
    AuHost au(leveled().json());
    Host clap(leveled().json());
    REQUIRE(au.opened == noErr);
    au.activate(4800);
    clap.activate(4800);
    const auto out = au.run(1, 4800, changes);
    CHECK(out == clap.run(1, 4800, 4800, changes));
    CHECK(out.front() == 1);
    CHECK(out.back() < 0.1);
}

TEST_CASE("auv2 and clap read each other's state") {
    const std::vector<ParamChange> changes{{0, "level", 0.25}, {0, "mode", 0}};
    AuHost au(leveled().json());
    Host clap(leveled().json());
    REQUIRE(au.opened == noErr);
    au.activate();
    clap.activate();
    au.run(1, 512, changes);
    clap.run(1, 512, 512, changes);
    const auto saved = au.save();
    CHECK(saved == clap.save());

    Host otherClap(leveled().json());
    CHECK(otherClap.load(saved));
    CHECK(otherClap.value("level") == doctest::Approx(0.25));
    AuHost otherAu(leveled().json());
    REQUIRE(otherAu.opened == noErr);
    CHECK(otherAu.load(clap.save()) == noErr);
    CHECK(otherAu.value("level") == doctest::Approx(0.25));
    CHECK(otherAu.save() == saved);
    CHECK(otherAu.load(saved, CFSTR("other")) != noErr);
}

TEST_CASE("auv2 latency") {
    Document d;
    d.nodes = node("n", "limiter", R"("lookahead":{"const":"5"},"truePeak":{"const":false})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "output_main:in");
    AuHost au(d.json());
    Host clap(d.json());
    REQUIRE(au.opened == noErr);
    au.activate();
    clap.activate();
    Float64 seconds = 0;
    UInt32 size = sizeof seconds;
    REQUIRE(AudioUnitGetProperty(au.unit, kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0, &seconds, &size) == noErr);
    const auto expected = clap.extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY)->get(clap.plugin);
    CHECK(expected > 0);
    CHECK(seconds * 48000 == doctest::Approx(expected));
}

TEST_CASE("an auv2 bundle without a readable graph does not open") { CHECK(AuHost("not json").opened != noErr); }
