// react2ap_devhost <plugin.clap>: runs the plugin in a window and loads it again whenever its files change.
// Prints a line of JSON for each load: {"loaded":"<plugin id>"} or {"errors":[{code,path,message}]}.
// The plugin runs on the engine in this program, so only the bundle's resources count.
#import <AppKit/AppKit.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "audio.h"
#include "engine/json.h"
#include "host.h"
#include "platform/file_dialog.h"

using namespace react2ap;
namespace fs = std::filesystem;

namespace {

constexpr CGFloat barHeight = 40, smallestWidth = 560;
constexpr double pollSeconds = 0.1;

// Differs after any file in the folder has changed.
std::string fingerprint(const fs::path& folder) {
    std::map<std::string, std::string> files;
    std::error_code error;
    for (fs::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        std::error_code gone;
        if (!it->is_regular_file(gone)) continue;
        const auto written = static_cast<int64_t>(it->last_write_time(gone).time_since_epoch().count());
        files[it->path().string()] = std::to_string(written) + "/" +
                                     std::to_string(it->file_size(gone));
    }
    std::string result;
    for (const auto& [name, state] : files) result += name + "\n" + state + "\n";
    return result;
}

// The keys of a piano, from C on, by their place on the keyboard: A W S E D F T G Y H U J K O L P ;
std::optional<int> semitoneOf(unsigned short keyCode) {
    constexpr std::array<unsigned short, 17> keys{0, 13, 1, 14, 2, 3, 17, 5, 16, 4, 32, 38, 40, 31, 37, 35, 41};
    const auto found = std::find(keys.begin(), keys.end(), keyCode);
    if (found == keys.end()) return {};
    return static_cast<int>(found - keys.begin());
}

}  // namespace

@interface DevWindow : NSObject <NSApplicationDelegate, NSWindowDelegate>
- (instancetype)initWithBundle:(const fs::path&)bundle;
@end

@implementation DevWindow {
    fs::path folder;
    std::unique_ptr<DevHost> host;
    std::unique_ptr<AudioDevice> audio;
    std::unique_ptr<FileDialog> dialog;
    const clap_plugin_gui_t* gui;  // Null while no screen is shown.
    ScreenSize declared, shown;
    BOOL isFitting;
    std::string loadedFiles, seenFiles;
    NSString* audioProblem;
    NSString* loadProblem;

    std::map<unsigned short, uint8_t> held;  // Notes by the key that plays them.
    int octave;

    NSWindow* window;
    NSView* area;  // Holds the plugin's screen.
    NSStackView* bar;
    NSPopUpButton* signal;
    NSInteger lastSignal;
    NSButton* play;
    NSTextField* tempo;
    NSButton* keyboard;
    NSTextField* status;
}

- (instancetype)initWithBundle:(const fs::path&)bundle {
    self = [super init];
    folder = bundle / "Contents" / "Resources";
    octave = 5;
    __weak DevWindow* weakSelf = self;
    host = std::make_unique<DevHost>([weakSelf](ScreenSize size) {
        [weakSelf fitTo:size];
        return true;
    });
    audio = std::make_unique<AudioDevice>(*host);
    return self;
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
    [self makeMenu];
    [self makeWindow];
    [self openAudio];
    loadedFiles = seenFiles = fingerprint(folder);
    [self load];
    [window center];
    [window makeKeyAndOrderFront:nil];
    [window makeFirstResponder:nil];  // Otherwise the tempo field has the focus and takes the piano's keys.
    [NSApp activateIgnoringOtherApps:YES];

    __weak DevWindow* weakSelf = self;
    // In the common modes they also run while a menu is open or the window is being resized.
    NSTimer* frames = [NSTimer timerWithTimeInterval:1.0 / 60 repeats:YES block:^(NSTimer*) { [weakSelf updateHost]; }];
    NSTimer* polls = [NSTimer timerWithTimeInterval:pollSeconds repeats:YES block:^(NSTimer*) { [weakSelf poll]; }];
    [NSRunLoop.mainRunLoop addTimer:frames forMode:NSRunLoopCommonModes];
    [NSRunLoop.mainRunLoop addTimer:polls forMode:NSRunLoopCommonModes];
    [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown | NSEventMaskKeyUp
                                          handler:^NSEvent*(NSEvent* event) { return [weakSelf playKey:event] ? nil : event; }];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)app {
    return YES;
}

- (void)applicationWillTerminate:(NSNotification*)notification {
    dialog.reset();
    audio.reset();
    gui = nullptr;
    host.reset();
}

- (void)updateHost {
    if (host) host->update();
}

- (void)poll {
    if (!host) return;
    if (audio->hasChanged()) [self openAudio];
    // Loads once nothing has changed since the last time, so not while the files are being written.
    const auto files = fingerprint(folder);
    if (files == seenFiles && files != loadedFiles) {
        loadedFiles = files;
        [self load];
    }
    seenFiles = files;
}

// ---- Plugin

- (void)load {
    const auto errors = host->load(folder);
    if (!errors.empty()) {
        std::cout << errorsToJson(errors) << std::endl;
        loadProblem = @(errors.front().message.c_str());
        [self showStatus];
        return;
    }
    // The window of the plugin before went with it.
    gui = nullptr;
    loadProblem = nil;
    held.clear();
    const auto& info = host->info();
    window.title = @(info.name.c_str());
    keyboard.enabled = host->takesMidi();
    [self openScreen];
    [self showStatus];
    std::cout << R"({"loaded":)" << jsonString(info.id) << "}" << std::endl;
}

- (void)openScreen {
    const auto* plugin = host->plugin();
    const auto* found = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
    ScreenSize size{static_cast<uint32_t>(smallestWidth), 0};
    window.styleMask &= ~NSWindowStyleMaskResizable;
    if (found && found->create(plugin, CLAP_WINDOW_API_COCOA, false)) {
        gui = found;
        gui->get_size(plugin, &size.width, &size.height);
        // Keeps the size the user has chosen, unless the plugin asks for another one now.
        const bool isSame = size == declared;
        declared = size;
        if (gui->can_resize(plugin)) {
            window.styleMask |= NSWindowStyleMaskResizable;
            if (isSame) {
                size = shown;
                gui->adjust_size(plugin, &size.width, &size.height);
                gui->set_size(plugin, size.width, size.height);
            }
        }
        clap_window_t parent{};
        parent.api = CLAP_WINDOW_API_COCOA;
        parent.cocoa = (__bridge void*)area;
        gui->set_parent(plugin, &parent);
        gui->show(plugin);
    } else {
        declared = {};
    }
    [self fitTo:size];
}

// ---- Window

- (void)fitTo:(ScreenSize)size {
    shown = size;
    isFitting = YES;
    [window setContentSize:NSMakeSize(std::max<CGFloat>(size.width, smallestWidth), size.height + barHeight)];
    isFitting = NO;
    [self arrange];
}

- (void)arrange {
    const NSSize content = window.contentView.bounds.size;
    bar.frame = NSMakeRect(0, content.height - barHeight, content.width, barHeight);
    area.frame = NSMakeRect(std::floor((content.width - shown.width) / 2), 0, shown.width, shown.height);
}

- (NSSize)windowWillResize:(NSWindow*)sender toSize:(NSSize)frameSize {
    if (!gui) return frameSize;
    const NSRect content = [window contentRectForFrameRect:NSMakeRect(0, 0, frameSize.width, frameSize.height)];
    auto width = static_cast<uint32_t>(std::max<CGFloat>(content.size.width, 1));
    auto height = static_cast<uint32_t>(std::max<CGFloat>(content.size.height - barHeight, 1));
    gui->adjust_size(host->plugin(), &width, &height);
    return [window frameRectForContentRect:NSMakeRect(0, 0, std::max<CGFloat>(width, smallestWidth), height + barHeight)].size;
}

- (void)windowDidResize:(NSNotification*)notification {
    if (isFitting) return;
    if (gui) {
        const NSSize content = window.contentView.bounds.size;
        ScreenSize size{static_cast<uint32_t>(content.width), static_cast<uint32_t>(std::max<CGFloat>(content.height - barHeight, 1))};
        gui->adjust_size(host->plugin(), &size.width, &size.height);
        gui->set_size(host->plugin(), size.width, size.height);
        shown = size;
    }
    [self arrange];
}

- (void)windowDidResignKey:(NSNotification*)notification {
    [self releaseKeys];
}

- (void)makeWindow {
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, smallestWidth, barHeight)
                                         styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
                                           backing:NSBackingStoreBuffered
                                             defer:NO];
    window.releasedWhenClosed = NO;
    window.title = @"React2AP";
    window.delegate = self;

    signal = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    // In the order of Signal.
    [signal addItemsWithTitles:@[ @"Silence", @"Sine 440 Hz", @"Noise", @"Audio file…", @"Audio input" ]];
    signal.target = self;
    signal.action = @selector(chooseSignal:);
    play = [NSButton buttonWithTitle:@"Play" target:self action:@selector(togglePlay:)];
    [play setButtonType:NSButtonTypePushOnPushOff];
    tempo = [NSTextField textFieldWithString:@"120"];
    tempo.target = self;
    tempo.action = @selector(changeTempo:);
    [tempo.widthAnchor constraintEqualToConstant:48].active = YES;
    keyboard = [NSButton checkboxWithTitle:@"Keyboard" target:self action:@selector(toggleKeyboard:)];
    keyboard.toolTip = @"Play notes with the keys A to ; and change the octave with Z and X";
    keyboard.enabled = NO;
    status = [NSTextField labelWithString:@""];
    status.lineBreakMode = NSLineBreakByTruncatingTail;
    status.textColor = NSColor.systemRedColor;
    [status setContentCompressionResistancePriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];

    bar = [NSStackView stackViewWithViews:@[ signal, play, tempo, [NSTextField labelWithString:@"BPM"], keyboard, status ]];
    bar.edgeInsets = NSEdgeInsetsMake(0, 10, 0, 10);
    bar.translatesAutoresizingMaskIntoConstraints = YES;
    area = [[NSView alloc] initWithFrame:NSZeroRect];
    [window.contentView addSubview:area];
    [window.contentView addSubview:bar];
    [self fitTo:{static_cast<uint32_t>(smallestWidth), 0}];
}

// Without it, the shortcuts for quitting and for editing text do nothing.
- (void)makeMenu {
    NSMenu* main = [NSMenu new];
    const auto add = [main](NSString* title) {
        NSMenuItem* item = [main addItemWithTitle:title action:nil keyEquivalent:@""];
        item.submenu = [[NSMenu alloc] initWithTitle:title];
        return item.submenu;
    };
    [add(@"React2AP") addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
    NSMenu* edit = add(@"Edit");
    [edit addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
    [edit addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"Z"];
    [edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    NSApp.mainMenu = main;
}

- (void)showStatus {
    NSString* problem = loadProblem ? loadProblem : audioProblem;
    status.stringValue = problem ? problem : @"";
    status.toolTip = status.stringValue;
}

// ---- Controls

- (void)openAudio {
    const auto problem = audio->open(lastSignal == static_cast<NSInteger>(Signal::device));
    audioProblem = problem.empty() ? nil : @(problem.c_str());
    [self showStatus];
}

- (void)chooseSignal:(id)sender {
    const auto chosen = static_cast<Signal>(signal.indexOfSelectedItem);
    if (chosen == Signal::file) {
        // Stays with the signal before until there is a file.
        [signal selectItemAtIndex:lastSignal];
        __weak DevWindow* weakSelf = self;
        dialog = openFileDialog({"wav", "aif", "aiff", "flac"}, [weakSelf](auto file) {
            if (file) [weakSelf playFile:*file];
        });
        return;
    }
    host->setSignal(chosen);
    [self useSignal:chosen];
}

- (void)playFile:(const fs::path&)file {
    std::string problem;
    if (host->setFile(file, problem)) {
        [self useSignal:Signal::file];
        return;
    }
    status.stringValue = @(problem.c_str());
}

- (void)useSignal:(Signal)next {
    const bool hadInput = lastSignal == static_cast<NSInteger>(Signal::device);
    lastSignal = static_cast<NSInteger>(next);
    [signal selectItemAtIndex:lastSignal];
    if (hadInput != (next == Signal::device)) [self openAudio];
    [self showStatus];
}

- (void)togglePlay:(id)sender {
    const bool on = play.state == NSControlStateValueOn;
    play.title = on ? @"Stop" : @"Play";
    host->setPlaying(on);
}

- (void)changeTempo:(id)sender {
    const double wanted = tempo.doubleValue;
    const double value = wanted > 0 ? std::clamp(wanted, 20.0, 999.0) : 120;
    tempo.stringValue = [NSString stringWithFormat:@"%g", value];
    host->setTempo(value);
    [window makeFirstResponder:nil];
}

- (void)toggleKeyboard:(id)sender {
    [self releaseKeys];
    [window makeFirstResponder:nil];  // Ends editing the tempo, which would take the keys.
}

// True when the key belongs to the piano.
- (BOOL)playKey:(NSEvent*)event {
    const auto key = event.keyCode;
    if (event.type == NSEventTypeKeyUp) {
        const auto found = held.find(key);
        if (found == held.end()) return NO;
        audio->play({0x80, found->second, 0});
        held.erase(found);
        return YES;
    }
    constexpr auto shortcuts = NSEventModifierFlagCommand | NSEventModifierFlagControl | NSEventModifierFlagOption;
    if (event.window != window || !keyboard.enabled || keyboard.state != NSControlStateValueOn || (event.modifierFlags & shortcuts) ||
        [window.firstResponder isKindOfClass:NSTextView.class])
        return NO;
    constexpr unsigned short z = 6, x = 7;
    if (key == z || key == x) {
        octave = std::clamp(octave + (key == z ? -1 : 1), 0, 9);
        return YES;
    }
    const auto semitone = semitoneOf(key);
    if (!semitone) return NO;
    const int note = octave * 12 + *semitone;
    if (event.isARepeat || note > 127 || held.contains(key)) return YES;
    held[key] = static_cast<uint8_t>(note);
    audio->play({0x90, static_cast<uint8_t>(note), 100});
    return YES;
}

- (void)releaseKeys {
    if (audio)
        for (const auto& [key, note] : held) audio->play({0x80, note, 0});
    held.clear();
}

@end

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: react2ap_devhost <plugin.clap>\n";
        return 2;
    }
    @autoreleasepool {
        NSApplication* app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        DevWindow* delegate = [[DevWindow alloc] initWithBundle:fs::absolute(argv[1])];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
