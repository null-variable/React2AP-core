// clap-wrapper includes a file of this name, which its build tool normally writes for one plugin.
// Objective-C class names are shared by the whole process and every plugin has this same binary, so the
// classes are made while running, under names that differ between the loaded binaries.
#pragma once

#import <AppKit/AppKit.h>
#import <AudioUnit/AUCocoaUIView.h>
#import <AudioUnit/AudioUnit.h>
#include <dlfcn.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include <cstdint>
#include <memory>
#include <string>

#include "detail/auv2/auv2_shared.h"

namespace react2ap_auv2 {

struct ViewState {
    free_audio::auv2_wrapper::ui_connection ui;
    uint32_t isOpen = 0;  // The audio unit clears it when it closes the screen first.
};

inline Class viewClass = nil;

inline ViewState*& stateOf(id view) {
    const auto offset = ivar_getOffset(class_getInstanceVariable(viewClass, "state"));
    return *reinterpret_cast<ViewState**>(reinterpret_cast<char*>(view) + offset);
}

template <typename... Arguments>
void callSuper(id view, SEL selector, Arguments... arguments) {
    objc_super target{view, class_getSuperclass(viewClass)};
    reinterpret_cast<void (*)(objc_super*, SEL, Arguments...)>(objc_msgSendSuper)(&target, selector, arguments...);
}

inline void close(ViewState& state) {
    const auto mutex = state.ui._mainThreadMutex;
    const ausdk::AUEntryGuard guard(mutex.get());
    if (state.isOpen) state.ui._destroyWindow();
    state.isOpen = 0;
}

inline void setFrame(id view, SEL selector, NSRect frame) {
    callSuper(view, selector, frame);
    auto* state = stateOf(view);
    if (!state) return;
    const auto mutex = state->ui._mainThreadMutex;
    const ausdk::AUEntryGuard guard(mutex.get());
    if (state->isOpen)
        state->ui._plugin->_ext._gui->set_size(state->ui._plugin->_plugin, static_cast<uint32_t>(frame.size.width),
                                               static_cast<uint32_t>(frame.size.height));
}

inline void viewDidMoveToWindow(id view, SEL selector) {
    if (auto* state = stateOf(view); state && ![view window]) close(*state);
    callSuper(view, selector);
}

inline void dealloc(id view, SEL selector) {
    if (auto* state = stateOf(view)) {
        stateOf(view) = nullptr;
        close(*state);
        delete state;
    }
    callSuper(view, selector);
}

inline NSView* createView(id, SEL, AudioUnit unit, NSSize) {
    auto state = std::make_unique<ViewState>();
    UInt32 size = sizeof state->ui;
    if (AudioUnitGetProperty(unit, free_audio::auv2_wrapper::ui_connection{}.identifier, kAudioUnitScope_Global, 0, &state->ui,
                             &size) != noErr)
        return nil;
    auto& ui = state->ui;
    const auto mutex = ui._mainThreadMutex;
    const ausdk::AUEntryGuard guard(mutex.get());
    const auto* plugin = ui._plugin->_plugin;
    const auto* gui = ui._plugin->_ext._gui;

    NSView* view = [[[viewClass alloc] initWithFrame:NSZeroRect] autorelease];
    ui._registerWindow(reinterpret_cast<clap_window_t*>(view), &state->isOpen);
    ui._createWindow();
    uint32_t width = 0, height = 0;
    if (!gui->get_size(plugin, &width, &height)) {
        ui._destroyWindow();
        return nil;
    }
    // Hosts send sizes that mean nothing, so the plugin decides.
    [view setFrame:NSMakeRect(0, 0, width, height)];
    clap_window_t parent;
    parent.api = CLAP_WINDOW_API_COCOA;
    parent.cocoa = view;
    gui->set_parent(plugin, &parent);
    if (gui->can_resize(plugin)) [view setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    gui->show(plugin);
    state->isOpen = 1;
    stateOf(view) = state.release();
    return view;
}

// Null when the classes could not be made.
inline Class factoryClass() {
    static const Class made = []() -> Class {
        // The classes stay registered, so their code has to stay too.
        Dl_info image{};
        if (!dladdr(&viewClass, &image) || !dlopen(image.dli_fname, RTLD_LOCAL | RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE)) return nil;
        const auto suffix = std::to_string(reinterpret_cast<uintptr_t>(&viewClass));

        viewClass = objc_allocateClassPair(NSView.class, ("React2APView_" + suffix).c_str(), 0);
        if (!viewClass) return nil;
        class_addIvar(viewClass, "state", sizeof(void*), alignof(void*) == 8 ? 3 : 2, "^v");
        class_addMethod(viewClass, @selector(setFrame:), reinterpret_cast<IMP>(setFrame), "v@:{CGRect={CGPoint=dd}{CGSize=dd}}");
        class_addMethod(viewClass, @selector(viewDidMoveToWindow), reinterpret_cast<IMP>(viewDidMoveToWindow), "v@:");
        class_addMethod(viewClass, @selector(dealloc), reinterpret_cast<IMP>(dealloc), "v@:");
        objc_registerClassPair(viewClass);

        const Class factory = objc_allocateClassPair(NSObject.class, ("React2APViewFactory_" + suffix).c_str(), 0);
        if (!factory) return nil;
        class_addProtocol(factory, @protocol(AUCocoaUIBase));
        class_addMethod(factory, @selector(uiViewForAudioUnit:withSize:), reinterpret_cast<IMP>(createView),
                        "@@:^{ComponentInstanceRecord=}{CGSize=dd}");
        class_addMethod(factory, @selector(interfaceVersion),
                        reinterpret_cast<IMP>(+[](id, SEL) -> unsigned int { return 0; }), "I@:");
        objc_registerClassPair(factory);
        return factory;
    }();
    return made;
}

}  // namespace react2ap_auv2

bool fillAudioUnitCocoaView(AudioUnitCocoaViewInfo* info, std::shared_ptr<Clap::Plugin>) {
    const Class factory = react2ap_auv2::factoryClass();
    Dl_info image{};
    if (!factory || !dladdr(&react2ap_auv2::viewClass, &image)) return false;
    // React2AP.component/Contents/MacOS/React2AP
    NSURL* binary = [NSURL fileURLWithPath:@(image.dli_fname)];
    NSURL* bundle = binary.URLByDeletingLastPathComponent.URLByDeletingLastPathComponent.URLByDeletingLastPathComponent;
    // The host releases both.
    info->mCocoaAUViewBundleLocation = static_cast<CFURLRef>([bundle retain]);
    info->mCocoaAUViewClass[0] = static_cast<CFStringRef>([NSStringFromClass(factory) retain]);
    return true;
}
