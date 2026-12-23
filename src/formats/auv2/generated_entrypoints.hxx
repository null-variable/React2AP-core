// clap-wrapper includes a file of this name, which its build tool normally writes for one plugin.
// This one serves every plugin: it takes the only plugin of the CLAP entry, whatever its id.
#pragma once

#include "detail/auv2/auv2_base_classes.h"

// Keeps the state under a key of its own instead of the "data" key that clap-wrapper uses.
class React2APAudioUnit : public free_audio::auv2_wrapper::WrapAsAUV2 {
    using Base = free_audio::auv2_wrapper::WrapAsAUV2;

public:
    explicit React2APAudioUnit(AudioComponentInstance instance) : Base("", "", 0, instance) {}

    OSStatus SaveState(CFPropertyListRef* list) override {
        if (const OSStatus status = Base::SaveState(list); status != noErr) return status;
        moveKey(*list, CFSTR(kAUPresetDataKey), CFSTR("react2ap"), *list);
        return noErr;
    }

    OSStatus RestoreState(CFPropertyListRef list) override {
        if (!list || CFGetTypeID(list) != CFDictionaryGetTypeID()) return kAudioUnitErr_InvalidPropertyValue;
        CFPropertyListRef renamed = CFRetain(list);
        if (!moveKey(list, CFSTR("react2ap"), CFSTR(kAUPresetDataKey), renamed)) {
            CFRelease(renamed);
            return kAudioUnitErr_InvalidPropertyValue;
        }
        const OSStatus status = Base::RestoreState(renamed);
        CFRelease(renamed);
        return status;
    }

private:
    // Replaces `result`, which the caller owns, by a copy of `list` with the key renamed.
    static bool moveKey(CFPropertyListRef list, CFStringRef from, CFStringRef to, CFPropertyListRef& result) {
        const auto source = static_cast<CFDictionaryRef>(list);
        const void* value = CFDictionaryGetValue(source, from);
        if (!value) return false;
        const auto copy = CFDictionaryCreateMutableCopy(nullptr, 0, source);
        CFDictionarySetValue(copy, to, value);
        CFDictionaryRemoveValue(copy, from);
        CFRelease(result);
        result = copy;
        return true;
    }
};

// Also answers the calls that bring MIDI. Every kind of plugin may have a MIDI input.
AUSDK_COMPONENT_ENTRY(ausdk::AUMusicDeviceFactory, React2APAudioUnit)
