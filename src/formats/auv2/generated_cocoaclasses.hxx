// clap-wrapper includes a file of this name, which its build tool normally writes for one plugin.
// The plugin has no screen yet. Its view class will need a name that differs between plugins, because
// Objective-C class names are shared by the whole process and every plugin has this same binary.
#pragma once

#include <AudioUnit/AudioUnit.h>

#include <memory>

#include "detail/auv2/auv2_shared.h"

bool fillAudioUnitCocoaView(AudioUnitCocoaViewInfo*, std::shared_ptr<Clap::Plugin>) { return false; }
