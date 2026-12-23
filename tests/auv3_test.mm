// Creates the audio unit of the extension in this process, from the same objects as the extension.
#import <AVFoundation/AVFoundation.h>
#import <AppKit/AppKit.h>
#import <CoreAudioKit/CoreAudioKit.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "clap_host.h"
#include "doctest/doctest.h"
#include "test_view.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

// With a limiter, so that there is latency to report.
std::string graphJson() {
    auto d = leveled();
    d.nodes += "," + node("n", "limiter", R"("lookahead":{"const":"5"},"truePeak":{"const":false})");
    d.edges = edge("input_main:out", "g:in") + "," + edge("g:out", "n:in") + "," + edge("n:out", "output_main:in");
    return midiThrough(d);
}

// Stays until the tests end, because the screen's files are read when it opens.
struct Folder {
    ~Folder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    const fs::path path = fs::temp_directory_path() / ("react2ap-auv3-" + std::to_string(getpid()));
};

const fs::path& bundleFolder() {
    static const Folder folder;
    return folder.path;
}

// Loaded once: another copy would bring classes of the same names.
Class principalClass() {
    static const Class loaded = [] {
        const auto built = fs::path(REACT2AP_AUV3_BINARY).parent_path().parent_path().parent_path();
        const auto path = bundleFolder() / built.filename();
        fs::create_directories(bundleFolder());
        fs::copy(built, path, fs::copy_options::recursive);
        fs::create_directories(path / "Contents" / "Resources");
        std::ofstream(path / "Contents" / "Resources" / "graph.json", std::ios::binary) << graphJson();
        void* library = dlopen((path / fs::relative(REACT2AP_AUV3_BINARY, built)).c_str(), RTLD_LOCAL | RTLD_NOW);
        const std::string problem = library ? "" : dlerror();
        REQUIRE_MESSAGE(library, problem);
        return NSClassFromString(@"React2APViewController");
    }();
    return loaded;
}

class Auv3Host {
public:
    Auv3Host() {
        const Class type = principalClass();
        REQUIRE((type != nil));
        controller = [type new];
        NSError* error = nil;
        unit = [controller createAudioUnitWithComponentDescription:{kAudioUnitType_MusicEffect, 'Mfl1', 'Vndr', 0, 0} error:&error];
        REQUIRE_MESSAGE((unit != nil), std::string(error.description.UTF8String ?: ""));
    }

    ~Auv3Host() {
        if (unit.renderResourcesAllocated) [unit deallocateRenderResources];
    }

    void activate(AUAudioFrameCount maxFrames = 512) {
        AVAudioFormat* format = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:48000 channels:2];
        REQUIRE([unit.inputBusses[0] setFormat:format error:nil]);
        REQUIRE([unit.outputBusses[0] setFormat:format error:nil]);
        unit.inputBusses[0].enabled = YES;
        unit.maximumFramesToRender = maxFrames;
        NSError* error = nil;
        const bool isReady = [unit allocateRenderResourcesAndReturnError:&error];
        REQUIRE_MESSAGE(isReady, std::string(error.description.UTF8String ?: ""));
    }

    // The left channel for a constant input, in one buffer.
    std::vector<float> run(float input, AUAudioFrameCount frames, const std::vector<ParamChange>& changes = {}) {
        for (const auto& change : changes)
            unit.scheduleParameterBlock(AUEventSampleTimeImmediate + change.time, 0, hashHostId(change.id),
                                        static_cast<AUValue>(change.value));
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
        // The unit leaves the pointers empty for the host to fill in.
        std::vector<float> source(frames, input);
        float* const samples = source.data();
        const auto status = unit.renderBlock(
            &flags, &time, frames, 0, &buffers.list,
            ^AUAudioUnitStatus(AudioUnitRenderActionFlags*, const AudioTimeStamp*, AUAudioFrameCount, NSInteger, AudioBufferList* list) {
                for (UInt32 i = 0; i < list->mNumberBuffers; ++i) list->mBuffers[i].mData = samples;
                return noErr;
            });
        REQUIRE(status == noErr);
        const auto* out = static_cast<const float*>(buffers.list.mBuffers[0].mData);
        return {out, out + frames};
    }

    // The bytes under the key of the plugin.
    std::string save() const {
        NSDictionary* state = unit.fullState;
        CHECK((state[@"clapState"] == nil));
        CHECK((state[@"manufacturer"] != nil));
        NSData* data = state[@"react2ap"];
        REQUIRE((data != nil));
        return {static_cast<const char*>(data.bytes), data.length};
    }

    void load(const std::string& bytes) {
        NSMutableDictionary* state = [unit.fullState mutableCopy];
        state[@"react2ap"] = [NSData dataWithBytes:bytes.data() length:bytes.size()];
        unit.fullState = state;
    }

    AUViewController<AUAudioUnitFactory>* controller;
    AUAudioUnit* unit;
};

}  // namespace

TEST_CASE("the auv3 plugin sounds like the clap plugin") {
    const std::vector<ParamChange> changes{{100, "level", 0.5}};
    Auv3Host au;
    Host clap(graphJson());
    au.activate(4800);
    clap.activate(4800);
    const auto out = au.run(0.5f, 4800, changes);
    CHECK(out == clap.run(0.5f, 4800, 4800, changes));
    CHECK(*std::max_element(out.begin(), out.end()) == doctest::Approx(0.5));
    CHECK(out.back() < 0.1);
    const auto latency = clap.extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY)->get(clap.plugin);
    CHECK(latency > 0);
    CHECK(au.unit.latency * 48000 == doctest::Approx(latency));
}

TEST_CASE("MIDI passes through the auv3 plugin at its time") {
    Auv3Host au;
    std::vector<clap_event_midi_t> played;
    auto* const events = &played;
    au.unit.MIDIOutputEventBlock = ^OSStatus(AUEventSampleTime time, uint8_t, NSInteger length, const uint8_t* bytes) {
        if (length == 3) events->push_back(midiEvent(static_cast<uint32_t>(time), bytes[0], bytes[1], bytes[2]));
        return noErr;
    };
    au.activate();
    const auto schedule = au.unit.scheduleMIDIEventBlock;
    REQUIRE((schedule != nil));
    const uint8_t on[] = {0x92, 60, 100}, off[] = {0x82, 64, 0};
    schedule(AUEventSampleTimeImmediate + 100, 0, 3, on);
    schedule(AUEventSampleTimeImmediate + 300, 0, 3, off);
    au.run(1, 512);
    CHECK(timesAndKeys(played) == std::vector<std::pair<uint32_t, int>>{{100, 60}, {300, 64}});
    REQUIRE(played.size() == 2);
    CHECK(played[0].data[0] == 0x92);
    CHECK(played[0].data[2] == 100);
    CHECK(played[1].data[0] == 0x82);
}

TEST_CASE("the auv3 view shows the plugin's screen") {
    @autoreleasepool {
        [NSApplication sharedApplication];
        Auv3Host au;
        CHECK(au.unit.providesUserInterface);
        CHECK(NSEqualSizes(au.controller.preferredContentSize, NSMakeSize(640, 400)));
        NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 500)
                                                       styleMask:NSWindowStyleMaskTitled
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        window.releasedWhenClosed = NO;
        NSView* view = au.controller.view;
        for (int i = 0; i < 2; ++i) {  // It can open again.
            [window.contentView addSubview:view];
            // The view controller opens the screen from the main queue.
            for (int tries = 0; tries < 500 && view.subviews.count == 0; ++tries)
                [NSRunLoop.mainRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
            REQUIRE(view.subviews.count == 1);
            view.frame = NSMakeRect(0, 0, 800, 500);
            view.needsLayout = YES;
            [view layoutSubtreeIfNeeded];
            CHECK(NSEqualSizes(view.subviews.firstObject.frame.size, NSMakeSize(800, 500)));
            [view removeFromSuperview];
            CHECK(view.subviews.count == 0);
        }
        [window close];
    }
}

TEST_CASE("the screen changes the size of the auv3 view") {
    @autoreleasepool {
        [NSApplication sharedApplication];
        Auv3Host au;
        const auto bundle = bundleFolder() / fs::path(REACT2AP_AUV3_BINARY).parent_path().parent_path().parent_path().filename();
        writeResizingPage(bundle);
        NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1000, 700)
                                                       styleMask:NSWindowStyleMaskTitled
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        window.releasedWhenClosed = NO;
        NSView* view = au.controller.view;
        [window.contentView addSubview:view];
        CHECK(runUntil([&] { return NSEqualSizes(au.controller.preferredContentSize, NSMakeSize(800, 500)); }));
        CHECK(NSEqualSizes(view.frame.size, NSMakeSize(800, 500)));
        REQUIRE(view.subviews.count == 1);
        CHECK(NSEqualSizes(view.subviews.firstObject.frame.size, NSMakeSize(800, 500)));
        [view removeFromSuperview];
        [window close];
        fs::remove_all(bundle / "Contents" / "Resources" / "ui");
    }
}

TEST_CASE("the auv3 host sees the values of a loaded preset") {
    @autoreleasepool {
        [NSApplication sharedApplication];
        Host clap(graphJson());
        clap.activate();
        clap.run(1, 512, 512, {{0, "level", 0.25}});
        Auv3Host au;
        const auto bundle = bundleFolder() / fs::path(REACT2AP_AUV3_BINARY).parent_path().parent_path().parent_path().filename();
        const auto presets = bundle / "Contents" / "Resources" / "presets";
        fs::create_directories(presets);
        std::ofstream(presets / "Quiet.r2preset", std::ios::binary) << clap.save();
        writeCallingPage(bundle, "preset.load", R"({"id":"factory:Quiet"})");
        AUParameter* level = [au.unit.parameterTree parameterWithAddress:hashHostId("level")];
        CHECK(level.value == 1);
        NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 640, 400)
                                                       styleMask:NSWindowStyleMaskTitled
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        window.releasedWhenClosed = NO;
        NSView* view = au.controller.view;
        [window.contentView addSubview:view];
        CHECK(runUntil([&] { return std::abs(level.value - 0.25) < 1e-6; }));
        CHECK(au.save() == clap.save());
        [view removeFromSuperview];
        [window close];
        fs::remove_all(presets);
        fs::remove_all(bundle / "Contents" / "Resources" / "ui");
    }
}

TEST_CASE("auv3 and clap read each other's state") {
    const std::vector<ParamChange> changes{{0, "level", 0.25}, {0, "mode", 0}};
    Auv3Host au;
    Host clap(graphJson());
    au.activate();
    clap.activate();
    au.run(1, 512, changes);
    clap.run(1, 512, 512, changes);
    const auto saved = au.save();
    CHECK(saved == clap.save());

    Host otherClap(graphJson());
    CHECK(otherClap.load(saved));
    CHECK(otherClap.value("level") == doctest::Approx(0.25));
    Auv3Host otherAu;
    otherAu.load(clap.save());
    CHECK([otherAu.unit.parameterTree parameterWithAddress:hashHostId("level")].value == doctest::Approx(0.25));
    CHECK(otherAu.save() == saved);
}
