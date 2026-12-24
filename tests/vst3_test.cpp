// Loads the built bundle through the loader of the VST3 SDK, as hosts do.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "clap_host.h"
#include "doctest/doctest.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#if defined(__APPLE__)
#include "test_view.h"
#elif defined(__linux__)
#include <poll.h>

#include <chrono>

#include "screen_page.h"
// Last, because of its macros.
#include <X11/Xlib.h>
#endif

using namespace react2ap;
using namespace react2ap::test;

namespace {

namespace Vst = Steinberg::Vst;
using Steinberg::kResultOk;

// A copy of the built bundle with a graph.json, loaded if the loader accepts it.
class Bundle {
public:
    explicit Bundle(const std::string& graphJson) {
        const auto built = fs::path(REACT2AP_VST3_BINARY).parent_path().parent_path().parent_path();
        folder = fs::temp_directory_path() / ("react2ap-vst3-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
        const auto path = folder / built.filename();
        fs::create_directories(folder);
        fs::copy(built, path, fs::copy_options::recursive);
        fs::create_directories(path / "Contents" / "Resources");
        std::ofstream(path / "Contents" / "Resources" / "graph.json", std::ios::binary) << graphJson;

        module = VST3::Hosting::Module::create(path.string(), error);
        // Keeps the library in memory where that is needed, while the module still ends in time.
        std::string problem;
        if (module && keepsLibraries)
            REQUIRE_MESSAGE(openLibrary(path / fs::relative(REACT2AP_VST3_BINARY, built), problem), problem);
    }

    ~Bundle() {
        module = nullptr;
        std::error_code ignored;
        fs::remove_all(folder, ignored);
    }

    VST3::Hosting::Module::Ptr module;
    std::string error;
    fs::path folder;
};

class Vst3Host {
public:
    explicit Vst3Host(const std::string& graphJson) : bundle(graphJson) {
        const auto& module = bundle.module;
        REQUIRE_MESSAGE(module, bundle.error);
        for (const auto& info : module->getFactory().classInfos())
            if (info.category() == kVstAudioEffectClass) classes.push_back(info);
        REQUIRE(classes.size() == 1);
        component = module->getFactory().createInstance<Vst::IComponent>(classes[0].ID());
        REQUIRE(component);
        REQUIRE(component->initialize(&application) == kResultOk);
        processor = Steinberg::FUnknownPtr<Vst::IAudioProcessor>(component);
        controller = Steinberg::FUnknownPtr<Vst::IEditController>(component);
        REQUIRE(processor);
        REQUIRE(controller);
    }

    ~Vst3Host() {
        if (component) {
            if (active) {
                processor->setProcessing(false);
                component->setActive(false);
            }
            component->terminate();
        }
        controller = nullptr;
        processor = nullptr;
        component = nullptr;
    }

    void activate(Steinberg::int32 maxFrames = 512) {
        Vst::ProcessSetup setup{Vst::kRealtime, Vst::kSample32, maxFrames, 48000};
        REQUIRE(processor->setupProcessing(setup) == kResultOk);
        REQUIRE(component->activateBus(Vst::kAudio, Vst::kInput, 0, true) == kResultOk);
        REQUIRE(component->activateBus(Vst::kAudio, Vst::kOutput, 0, true) == kResultOk);
        REQUIRE(component->setActive(true) == kResultOk);
        processor->setProcessing(true);
        active = true;
    }

    // The left channel for a constant input, in one buffer.
    std::vector<float> run(float input, uint32_t frames, const std::vector<ParamChange>& changes = {}) {
        std::vector<float> left(frames, input), right(frames, input), out(frames, 9), other(frames, 9);
        float* inputs[] = {left.data(), right.data()};
        float* outputs[] = {out.data(), other.data()};
        Vst::AudioBusBuffers in, output;
        in.numChannels = output.numChannels = 2;
        in.channelBuffers32 = inputs;
        output.channelBuffers32 = outputs;
        Vst::ParameterChanges events, sent;
        for (const auto& change : changes) {
            Steinberg::int32 index = 0;
            auto* queue = events.addParameterData(hashHostId(change.id), index);
            REQUIRE(queue);
            queue->addPoint(static_cast<Steinberg::int32>(change.time), change.value, index);
        }
        Vst::ProcessData data;
        data.processMode = Vst::kRealtime;
        data.symbolicSampleSize = Vst::kSample32;
        data.numSamples = static_cast<Steinberg::int32>(frames);
        data.numInputs = data.numOutputs = 1;
        data.inputs = &in;
        data.outputs = &output;
        data.inputParameterChanges = &events;
        data.outputParameterChanges = &sent;
        data.inputEvents = &midiIn;
        data.outputEvents = &midiOut;
        REQUIRE(processor->process(data) == kResultOk);
        return out;
    }

    std::string save() const {
        Steinberg::MemoryStream stream;
        REQUIRE(component->getState(&stream) == kResultOk);
        return {stream.getData(), static_cast<size_t>(stream.getSize())};
    }

    bool load(std::string bytes) const {
        Steinberg::MemoryStream stream(bytes.data(), static_cast<Steinberg::TSize>(bytes.size()));
        return component->setState(&stream) == kResultOk;
    }

    Bundle bundle;  // Unloaded after everything that comes from it.
    std::vector<VST3::Hosting::ClassInfo> classes;
    Steinberg::IPtr<Vst::IComponent> component;
    Steinberg::IPtr<Vst::IAudioProcessor> processor;
    Steinberg::IPtr<Vst::IEditController> controller;
    Vst::EventList midiIn, midiOut;

private:
    Vst::HostApplication application;
    bool active = false;
};

}  // namespace

TEST_CASE("the vst3 plugin describes itself") {
    Vst3Host host(leveled().json());
    CHECK(host.classes[0].ID().toString() == "7B289353544C56E9BFDF9C160A2BDA5A");
    CHECK(host.classes[0].name() == "My Filter");
    CHECK(host.component->getBusCount(Vst::kAudio, Vst::kInput) == 1);
    CHECK(host.component->getBusCount(Vst::kAudio, Vst::kOutput) == 1);

    bool hasBypass = false;
    std::vector<Vst::ParamID> ids;
    for (Steinberg::int32 i = 0; i < host.controller->getParameterCount(); ++i) {
        Vst::ParameterInfo info{};
        REQUIRE(host.controller->getParameterInfo(i, info) == kResultOk);
        ids.push_back(info.id);
        if (info.id == hashHostId("bypass")) hasBypass = (info.flags & Vst::ParameterInfo::kIsBypass) != 0;
    }
    CHECK(hasBypass);
    for (const char* id : {"level", "bypass", "mode"}) CHECK(std::count(ids.begin(), ids.end(), hashHostId(id)) == 1);
}

TEST_CASE("the vst3 plugin sounds like the clap plugin") {
    const std::vector<ParamChange> changes{{100, "level", 2.0 / 3}};
    Vst3Host vst3(leveled().json());
    Host clap(leveled().json());
    vst3.activate(4800);
    clap.activate(4800);
    const auto out = vst3.run(1, 4800, changes);
    CHECK(out == clap.run(1, 4800, 4800, changes));
    CHECK(out.front() == 1);
    CHECK(out.back() == doctest::Approx(0.1));
}

TEST_CASE("vst3 and clap read each other's state") {
    const std::vector<ParamChange> changes{{0, "level", 0.25}, {0, "mode", 0}};
    Vst3Host vst3(leveled().json());
    Host clap(leveled().json());
    vst3.activate();
    clap.activate();
    vst3.run(1, 512, changes);
    clap.run(1, 512, 512, changes);
    const auto saved = vst3.save();
    CHECK(saved == clap.save());

    Host otherClap(leveled().json());
    CHECK(otherClap.load(saved));
    CHECK(otherClap.value("level") == doctest::Approx(0.25));
    Vst3Host otherVst3(leveled().json());
    CHECK(otherVst3.load(clap.save()));
    CHECK(otherVst3.controller->getParamNormalized(hashHostId("level")) == doctest::Approx(0.25));
    CHECK(otherVst3.save() == saved);
}

TEST_CASE("MIDI passes through the vst3 plugin at its time") {
    Vst3Host host(midiThrough());
    for (const auto direction : {Vst::kInput, Vst::kOutput}) {
        CHECK(host.component->getBusCount(Vst::kEvent, direction) == 1);
        CHECK(host.component->activateBus(Vst::kEvent, direction, 0, true) == kResultOk);
    }
    host.activate();
    Vst::Event on{}, off{};
    on.type = Vst::Event::kNoteOnEvent;
    on.sampleOffset = 100;
    on.noteOn.channel = 2;
    on.noteOn.pitch = 60;
    on.noteOn.velocity = 100 / 127.0f;
    off.type = Vst::Event::kNoteOffEvent;
    off.sampleOffset = 300;
    off.noteOff.channel = 2;
    off.noteOff.pitch = 60;
    host.midiIn.addEvent(on);
    host.midiIn.addEvent(off);
    host.run(1, 512);

    REQUIRE(host.midiOut.getEventCount() == 2);
    Vst::Event event{};
    REQUIRE(host.midiOut.getEvent(0, event) == kResultOk);
    CHECK(event.type == Vst::Event::kNoteOnEvent);
    CHECK(event.sampleOffset == 100);
    CHECK(event.noteOn.channel == 2);
    CHECK(event.noteOn.pitch == 60);
    CHECK(event.noteOn.velocity == doctest::Approx(100 / 127.0));
    REQUIRE(host.midiOut.getEvent(1, event) == kResultOk);
    CHECK(event.type == Vst::Event::kNoteOffEvent);
    CHECK(event.sampleOffset == 300);
    CHECK(event.noteOff.channel == 2);
    CHECK(event.noteOff.pitch == 60);
}

TEST_CASE("vst3 latency") {
    Document d;
    d.nodes = node("n", "limiter", R"("lookahead":{"const":"5"},"truePeak":{"const":false})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "output_main:in");
    Vst3Host vst3(d.json());
    Host clap(d.json());
    REQUIRE_MESSAGE(clap.logged.empty(), clap.logged);
    vst3.activate();
    clap.activate();
    const auto expected = clap.extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY)->get(clap.plugin);
    CHECK(expected > 0);
    CHECK(vst3.processor->getLatencySamples() == expected);
}

#if defined(__APPLE__)
namespace {

// Gives the view the size it asks for. Lives on the stack, so it does not count references.
class Frame final : public Steinberg::IPlugFrame {
public:
    Steinberg::tresult PLUGIN_API resizeView(Steinberg::IPlugView* view, Steinberg::ViewRect* size) override {
        ++requests;
        return accepts ? view->onSize(size) : Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID, void** object) override {
        *object = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    int requests = 0;
    bool accepts = true;
};

}  // namespace

TEST_CASE("the screen changes the size of the vst3 view") {
    const TestView parent;
    Frame frame;
    Vst3Host host(leveled().json());
    writeResizingPage(host.bundle.folder / "React2AP.vst3");
    auto view = Steinberg::owned(host.controller->createView(Vst::ViewType::kEditor));
    REQUIRE(view);
    REQUIRE(view->setFrame(&frame) == kResultOk);
    Steinberg::ViewRect size;  // The wrapper opens the view at the size the host asked about.
    REQUIRE(view->getSize(&size) == kResultOk);
    REQUIRE(view->attached(parent.handle(), Steinberg::kPlatformTypeNSView) == kResultOk);
    SUBCASE("when the host agrees") {}
    SUBCASE("but not when the host refuses") { frame.accepts = false; }
    CHECK(runUntil([&] { return frame.requests == 1; }));
    CHECK(parent.childWidth() == (frame.accepts ? 800 : 640));
    CHECK(parent.childHeight() == (frame.accepts ? 500 : 400));
    view->setFrame(nullptr);
    view->removed();
}

TEST_CASE("the vst3 view shows the plugin's screen") {
    const TestView parent;
    Vst3Host host(leveled().json());
    for (const bool again : {false, true}) {  // Opens again at the size it had.
        auto view = Steinberg::owned(host.controller->createView(Vst::ViewType::kEditor));
        REQUIRE(view);
        CHECK(view->isPlatformTypeSupported(Steinberg::kPlatformTypeNSView) == kResultOk);
        Steinberg::ViewRect size;
        REQUIRE(view->getSize(&size) == kResultOk);
        CHECK(size.getWidth() == (again ? 800 : 640));
        CHECK(size.getHeight() == (again ? 500 : 400));
        CHECK(view->canResize() == kResultOk);
        REQUIRE(view->attached(parent.handle(), Steinberg::kPlatformTypeNSView) == kResultOk);
        REQUIRE(parent.children() == 1);
        size = {0, 0, 800, 500};
        CHECK(view->onSize(&size) == kResultOk);
        CHECK(parent.childWidth() == 800);
        CHECK(parent.childHeight() == 500);
        CHECK(view->removed() == kResultOk);
        view = nullptr;
        CHECK(parent.children() == 0);
    }
}
#endif

#if defined(__linux__)
namespace {

// The event loop of a host, which it offers through the frame. Lives on the stack like the frame above.
class RunLoopFrame final : public Steinberg::IPlugFrame, public Steinberg::Linux::IRunLoop {
public:
    Steinberg::tresult PLUGIN_API resizeView(Steinberg::IPlugView* view, Steinberg::ViewRect* size) override {
        return view->onSize(size);
    }
    Steinberg::tresult PLUGIN_API registerEventHandler(Steinberg::Linux::IEventHandler* handler,
                                                       Steinberg::Linux::FileDescriptor descriptor) override {
        handlers.emplace_back(handler, descriptor);
        return kResultOk;
    }
    Steinberg::tresult PLUGIN_API unregisterEventHandler(Steinberg::Linux::IEventHandler* handler) override {
        std::erase_if(handlers, [&](const auto& entry) { return entry.first == handler; });
        return kResultOk;
    }
    Steinberg::tresult PLUGIN_API registerTimer(Steinberg::Linux::ITimerHandler* timer, Steinberg::Linux::TimerInterval) override {
        timers.push_back(timer);
        return kResultOk;
    }
    Steinberg::tresult PLUGIN_API unregisterTimer(Steinberg::Linux::ITimerHandler* timer) override {
        std::erase(timers, timer);
        return kResultOk;
    }
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID id, void** object) override {
        const bool isLoop = Steinberg::FUnknownPrivate::iidEqual(id, Steinberg::Linux::IRunLoop_iid);
        *object = isLoop ? static_cast<Steinberg::Linux::IRunLoop*>(this) : nullptr;
        return isLoop ? kResultOk : Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    // Until `isDone`, for 30 seconds at most.
    template <typename Done>
    bool runUntil(Done&& isDone) {
        for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30); std::chrono::steady_clock::now() < end;) {
            for (const auto& [handler, descriptor] : std::vector(handlers)) {
                pollfd wanted{descriptor, POLLIN, 0};
                if (poll(&wanted, 1, 0) > 0) handler->onFDIsSet(descriptor);
            }
            for (auto* timer : std::vector(timers)) timer->onTimer();
            if (isDone()) return true;
            poll(nullptr, 0, 10);
        }
        return false;
    }

    std::vector<std::pair<Steinberg::Linux::IEventHandler*, int>> handlers;
    std::vector<Steinberg::Linux::ITimerHandler*> timers;
};

}  // namespace

TEST_CASE("the vst3 view shows the plugin's screen on Linux") {
    Display* display = XOpenDisplay(nullptr);
    REQUIRE_MESSAGE(display, "This test needs an X server. Run it with xvfb-run.");
    const auto window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 800, 600, 0, 0, 0);
    XMapWindow(display, window);
    XSync(display, 0);
    {
        RunLoopFrame frame;
        Vst3Host host(leveled().json());
        const auto resources = host.bundle.folder / "React2AP.vst3" / "Contents" / "Resources";
        fs::create_directories(resources / "ui");
        std::ofstream(resources / "ui" / "index.html", std::ios::binary) << page;
        std::ofstream(resources / "ui" / "app.js", std::ios::binary) << script;
        fs::create_symlink(REACT2AP_SCREEN_BINARY, resources / "react2ap_screen");

        auto view = Steinberg::owned(host.controller->createView(Vst::ViewType::kEditor));
        REQUIRE(view);
        CHECK(view->isPlatformTypeSupported(Steinberg::kPlatformTypeX11EmbedWindowID) == kResultOk);
        REQUIRE(view->setFrame(&frame) == kResultOk);
        Steinberg::ViewRect size;
        REQUIRE(view->getSize(&size) == kResultOk);
        REQUIRE(view->attached(reinterpret_cast<void*>(window), Steinberg::kPlatformTypeX11EmbedWindowID) == kResultOk);
        CHECK(!frame.handlers.empty());
        CHECK(frame.runUntil([&] { return host.save().find("done|") != std::string::npos; }));
        CHECK(view->removed() == kResultOk);
        view->setFrame(nullptr);
        view = nullptr;
        CHECK(frame.handlers.empty());
        CHECK(frame.timers.empty());
    }
    XDestroyWindow(display, window);
    XCloseDisplay(display);
}
#endif

TEST_CASE("a vst3 bundle without a readable graph does not load") { CHECK(!Bundle("not json").module); }
