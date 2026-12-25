cmake_minimum_required(VERSION 3.25)
project(React2AP-core VERSION 0.1.0 LANGUAGES C CXX)

option(REACT2AP_BUILD_TESTS "Build the unit tests" ${PROJECT_IS_TOP_LEVEL})
set(REACT2AP_SANITIZE "" CACHE STRING "Value for -fsanitize=, e.g. address,undefined")
option(REACT2AP_FUZZ "Build the fuzz targets with libFuzzer, which Apple's Clang does not have" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_OBJCXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

if(APPLE)
  enable_language(OBJC OBJCXX)  # clap-wrapper
endif()
if(WIN32)
  add_compile_definitions(NOMINMAX)  # The macros min and max of windows.h break std::min and std::max.
  # Inside every binary, so that plugins do not need the Visual C++ redistributable.
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)  # For dependencies that ask for an older CMake.
endif()

# For the dependencies too: the linker keeps one copy of each template function, and AddressSanitizer
# reports overflows that are not there when that copy comes from code built without it.
if(REACT2AP_SANITIZE)
  add_compile_options(-fsanitize=${REACT2AP_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${REACT2AP_SANITIZE})
endif()
if(REACT2AP_FUZZ)
  add_compile_options(-fsanitize=fuzzer-no-link)  # Tells the fuzzer which code an input reaches.
endif()

include(cmake/dependencies.cmake)

add_library(react2ap_options INTERFACE)
if(MSVC)
  target_compile_options(react2ap_options INTERFACE /W4 /utf-8)
else()
  target_compile_options(react2ap_options INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
endif()

add_library(react2ap_engine STATIC
  src/blocks/registry.cpp
  src/blocks/allpass/allpass.cpp
  src/blocks/analyzer/analyzer.cpp
  src/blocks/arpeggiator/arpeggiator.cpp
  src/blocks/chord/chord.cpp
  src/blocks/chorus/chorus.cpp
  src/blocks/comb/comb.cpp
  src/blocks/bitcrusher/bitcrusher.cpp
  src/blocks/compressor/compressor.cpp
  src/blocks/convolution/convolution.cpp
  src/blocks/correlation/correlation.cpp
  src/blocks/crossover/crossover.cpp
  src/blocks/dcBlock/dcBlock.cpp
  src/blocks/delay/delay.cpp
  src/blocks/delaySamples/delaySamples.cpp
  src/blocks/dynamicEq/dynamicEq.cpp
  src/blocks/envelope/envelope.cpp
  src/blocks/envelopeFollower/envelopeFollower.cpp
  src/blocks/eq/eq.cpp
  src/blocks/feedback/feedback.cpp
  src/blocks/filter/filter.cpp
  src/blocks/flanger/flanger.cpp
  src/blocks/fm/fm.cpp
  src/blocks/formantFilter/formantFilter.cpp
  src/blocks/formantShift/formantShift.cpp
  src/blocks/freqShift/freqShift.cpp
  src/blocks/gain/gain.cpp
  src/blocks/gate/gate.cpp
  src/blocks/granular/granular.cpp
  src/blocks/lfo/lfo.cpp
  src/blocks/limiter/limiter.cpp
  src/blocks/loudness/loudness.cpp
  src/blocks/macro/macro.cpp
  src/blocks/meter/meter.cpp
  src/blocks/midiSource/midiSource.cpp
  src/blocks/mix/mix.cpp
  src/blocks/noise/noise.cpp
  src/blocks/noteFilter/noteFilter.cpp
  src/blocks/oscillator/oscillator.cpp
  src/blocks/oversample/oversample.cpp
  src/blocks/pan/pan.cpp
  src/blocks/phaser/phaser.cpp
  src/blocks/pitchCorrect/pitchCorrect.cpp
  src/blocks/pitchDetect/pitchDetect.cpp
  src/blocks/pitchShift/pitchShift.cpp
  src/blocks/polarity/polarity.cpp
  src/blocks/random/random.cpp
  src/blocks/reverb/reverb.cpp
  src/blocks/ringMod/ringMod.cpp
  src/blocks/rotary/rotary.cpp
  src/blocks/sampler/sampler.cpp
  src/blocks/saturator/saturator.cpp
  src/blocks/scaleQuantize/scaleQuantize.cpp
  src/blocks/scope/scope.cpp
  src/blocks/select/select.cpp
  src/blocks/spectral/spectral.cpp
  src/blocks/stepSequencer/stepSequencer.cpp
  src/blocks/stereo/stereo.cpp
  src/blocks/transient/transient.cpp
  src/blocks/transpose/transpose.cpp
  src/blocks/tremolo/tremolo.cpp
  src/blocks/velocityCurve/velocityCurve.cpp
  src/blocks/vibrato/vibrato.cpp
  src/blocks/voice/voice.cpp
  src/blocks/vocoder/vocoder.cpp
  src/blocks/voices/voices.cpp
  src/blocks/waveshaper/waveshaper.cpp
  src/blocks/wavetable/wavetable.cpp
  src/dsp/fft.cpp
  src/engine/block_library.cpp
  src/engine/catalog.cpp
  src/engine/catalog_json.cpp
  src/engine/checksum.cpp
  src/engine/engine.cpp
  src/engine/graph.cpp
  src/engine/graph_check.cpp
  src/engine/json.cpp
  src/engine/node_graph.cpp
  src/engine/node_graph_process.cpp
  src/engine/parameter_text.cpp
  src/engine/parameters.cpp
  src/engine/semver.cpp
  src/engine/session.cpp
  src/engine/state.cpp
  src/platform/background.cpp
  src/platform/realtime_pool.cpp
  src/resources/impulse.cpp
  src/resources/sample.cpp
  src/resources/wavetable.cpp
)
target_include_directories(react2ap_engine PUBLIC src PRIVATE include)
target_compile_definitions(react2ap_engine PRIVATE REACT2AP_VERSION="${PROJECT_VERSION}")
target_link_libraries(react2ap_engine PUBLIC react2ap_options PRIVATE
  react2ap_choc react2ap_dr_libs react2ap_r8brain react2ap_stretch PFFFT::PFFFT Threads::Threads ${CMAKE_DL_LIBS})

# The messages between the plugin's screen and the engine.
add_library(react2ap_bridge STATIC
  src/bridge/bridge.cpp src/bridge/message.cpp src/bridge/presets.cpp src/bridge/screen.cpp
  src/bridge/versions.cpp src/platform/files.cpp)
target_compile_definitions(react2ap_bridge PRIVATE REACT2AP_VERSION="${PROJECT_VERSION}")
target_link_libraries(react2ap_bridge PUBLIC react2ap_engine react2ap_choc)

add_library(react2ap_plugin STATIC src/formats/clap_plugin.cpp)
target_link_libraries(react2ap_plugin PUBLIC
  react2ap_bridge react2ap_engine react2ap_clap_headers react2ap_choc clap-wrapper-extensions)
if(APPLE)
  target_sources(react2ap_plugin PRIVATE src/platform/file_dialog_mac.mm src/platform/web_screen_mac.mm)
  target_link_libraries(react2ap_plugin PUBLIC
    "-framework AppKit" "-framework UniformTypeIdentifiers" "-framework WebKit")
elseif(WIN32)
  target_sources(react2ap_plugin PRIVATE src/platform/file_dialog_win.cpp src/platform/web_screen_win.cpp)
  target_compile_definitions(react2ap_plugin PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00)
  target_link_libraries(react2ap_plugin PUBLIC gdi32 ole32 shell32 user32 uuid)
else()
  target_sources(react2ap_plugin PRIVATE src/platform/web_screen_linux.cpp)
  target_link_libraries(react2ap_plugin PUBLIC ${CMAKE_DL_LIBS})

  # Shows the screen for the plugin, which has it in its resources and does not use GTK itself.
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(react2ap_gtk REQUIRED IMPORTED_TARGET webkit2gtk-4.1 gtk+-3.0 x11)
  add_executable(react2ap_screen apps/screen/main_linux.cpp)
  target_link_libraries(react2ap_screen PRIVATE react2ap_bridge react2ap_choc PkgConfig::react2ap_gtk)
endif()

# The plugin binary, the same for every plugin. The build tool adds graph.json and the screen to it.
add_library(react2ap_clap MODULE src/formats/clap_entry.cpp)
target_link_libraries(react2ap_clap PRIVATE react2ap_plugin)
set_target_properties(react2ap_clap PROPERTIES
  OUTPUT_NAME React2AP PREFIX "" SUFFIX ".clap"
  BUNDLE ON BUNDLE_EXTENSION clap)

# The entry for clap-wrapper, not visible from outside. It is a library of its own because the wrapper
# compiles its targets with -fno-char8_t, which changes standard library types.
add_library(react2ap_wrapped_entry OBJECT src/formats/clap_entry.cpp)
target_link_libraries(react2ap_wrapped_entry PUBLIC react2ap_plugin)
target_compile_definitions(react2ap_wrapped_entry PRIVATE CLAP_EXPORT=)

add_library(react2ap_vst3 MODULE)
target_link_libraries(react2ap_vst3 PRIVATE react2ap_wrapped_entry)
target_add_vst3_wrapper(TARGET react2ap_vst3 OUTPUT_NAME React2AP WINDOWS_FOLDER_VST3 TRUE
  ASSET_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Only the entry points are visible. The C++ library in the plugin must not mix with the one of the DAW.
  foreach(format clap vst3)
    set(exports ${PROJECT_SOURCE_DIR}/cmake/exports/${format}.map)
    target_link_options(react2ap_${format} PRIVATE "LINKER:--version-script=${exports}")
    set_property(TARGET react2ap_${format} APPEND PROPERTY LINK_DEPENDS ${exports})
  endforeach()
endif()

# The same as AUv2. This does not use target_add_auv2_wrapper, which builds the ids of one plugin into
# the binary. The files in src/formats/auv2 take the place of the ones it generates.
if(APPLE)
  guarantee_auv2sdk()
  set(auv2_wrapper ${clap_wrapper_SOURCE_DIR}/src)
  set(auv2_sources
    ${auv2_wrapper}/wrapasauv2.cpp
    ${auv2_wrapper}/detail/auv2/auv2_shared.mm
    ${auv2_wrapper}/detail/auv2/parameter.cpp
    ${auv2_wrapper}/detail/auv2/process.cpp
    ${auv2_wrapper}/detail/auv2/wrappedview.mm
    ${auv2_wrapper}/detail/os/macos.mm
  )
  add_library(react2ap_auv2 MODULE ${auv2_sources})
  # The wrapper turns warnings into errors, and its code does not pass ours.
  set_source_files_properties(${auv2_sources} PROPERTIES COMPILE_OPTIONS "-Wno-shadow;-fno-char8_t")
  target_include_directories(react2ap_auv2 PRIVATE src/formats/auv2 ${auv2_wrapper})
  target_link_libraries(react2ap_auv2 PRIVATE react2ap_wrapped_entry base-sdk-auv2 clap
    clap-wrapper-extensions clap-wrapper-shared-detail clap-wrapper-compile-options
    "-framework AppKit" "-framework AudioToolbox" "-framework CoreFoundation"
    "-framework CoreMIDI" "-framework Foundation")
  set_target_properties(react2ap_auv2 PROPERTIES
    OUTPUT_NAME React2AP BUNDLE ON BUNDLE_EXTENSION component
    MACOSX_BUNDLE_INFO_PLIST ${PROJECT_SOURCE_DIR}/src/formats/auv2/Info.plist)

  # The same as AUv3: an extension inside an app. target_add_auv3_wrapper would also need Xcode.
  set(auv3_files ${PROJECT_SOURCE_DIR}/src/formats/auv3)
  set(auv3_sources
    ${auv2_wrapper}/wrapasauv3.mm
    ${auv2_wrapper}/detail/auv3/auv3_audiounit.mm
    ${auv2_wrapper}/detail/auv3/auv3_channellayout.mm
    ${auv2_wrapper}/detail/auv3/auv3_parameters.mm
    ${auv2_wrapper}/detail/auv3/process.mm
  )
  add_library(react2ap_auv3_objects OBJECT ${auv3_sources} ${auv2_wrapper}/detail/os/macos.mm)
  set_source_files_properties(${auv3_sources} PROPERTIES COMPILE_OPTIONS "-Wno-shadow;-fno-char8_t")
  target_compile_options(react2ap_auv3_objects PRIVATE -fobjc-arc -fapplication-extension)
  target_include_directories(react2ap_auv3_objects PRIVATE ${auv3_files} ${auv2_wrapper})
  target_link_libraries(react2ap_auv3_objects
    PRIVATE clap clap-wrapper-compile-options
    PUBLIC clap-wrapper-extensions clap-wrapper-shared-detail
      "-framework AppKit" "-framework AudioToolbox" "-framework AVFoundation" "-framework CoreAudio"
      "-framework CoreAudioKit" "-framework CoreMIDI" "-framework Foundation")

  add_executable(react2ap_auv3 MACOSX_BUNDLE)
  target_link_libraries(react2ap_auv3 PRIVATE react2ap_auv3_objects react2ap_wrapped_entry)
  target_link_options(react2ap_auv3 PRIVATE -fapplication-extension -e _NSExtensionMain)
  set_target_properties(react2ap_auv3 PROPERTIES
    OUTPUT_NAME React2AP BUNDLE_EXTENSION appex LINKER_LANGUAGE CXX
    RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/React2AP.app/Contents/PlugIns
    MACOSX_BUNDLE_INFO_PLIST ${auv3_files}/Extension.plist)
  # Only a sandboxed extension is registered. Signing again with --preserve-metadata=entitlements keeps this.
  add_custom_command(TARGET react2ap_auv3 POST_BUILD VERBATIM COMMAND
    codesign -s - -f --entitlements ${auv3_files}/Extension.entitlements $<TARGET_BUNDLE_DIR:react2ap_auv3>)

endif()

# Renders a graph without a window or an audio device, for `react2ap test`.
add_library(react2ap_rendering STATIC apps/runner/job.cpp apps/runner/render.cpp)
target_link_libraries(react2ap_rendering PUBLIC react2ap_bridge react2ap_engine react2ap_choc PRIVATE react2ap_dr_libs)
add_executable(react2ap_runner apps/runner/main.cpp)
target_link_libraries(react2ap_runner PRIVATE react2ap_rendering)

# Runs a plugin in a window of its own.
add_library(react2ap_hosting STATIC
  apps/devhost/app_memory.cpp apps/devhost/folder_watch.cpp apps/devhost/host.cpp apps/devhost/piano.cpp)
target_link_libraries(react2ap_hosting PUBLIC react2ap_plugin)
add_library(react2ap_window STATIC apps/devhost/audio.cpp)
target_link_libraries(react2ap_window PUBLIC react2ap_hosting)
# For `react2ap dev`.
add_executable(react2ap_devhost apps/devhost/main.cpp)
target_link_libraries(react2ap_devhost PRIVATE react2ap_window)
if(APPLE)
  target_sources(react2ap_window PRIVATE apps/devhost/default_device_mac.cpp apps/devhost/window_mac.mm)
  set_source_files_properties(apps/devhost/window_mac.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
  target_link_libraries(react2ap_window PUBLIC
    "-framework CoreAudio" "-framework CoreFoundation" "-framework CoreMIDI")
  # The program is a single file, so the reason for using the microphone has to be inside it.
  set(devhost_info ${PROJECT_SOURCE_DIR}/apps/devhost/Info.plist)
  target_link_options(react2ap_devhost PRIVATE "LINKER:-sectcreate,__TEXT,__info_plist,${devhost_info}")
  set_target_properties(react2ap_devhost PROPERTIES LINK_DEPENDS ${devhost_info})

  # The app around the AUv3 extension is the plugin as a program.
  set(app_files ${PROJECT_SOURCE_DIR}/apps/standalone)
  add_executable(react2ap_app MACOSX_BUNDLE ${app_files}/main_mac.mm)
  target_include_directories(react2ap_app PRIVATE ${PROJECT_SOURCE_DIR})
  target_compile_options(react2ap_app PRIVATE -fobjc-arc)
  target_link_libraries(react2ap_app PRIVATE react2ap_window)
  add_dependencies(react2ap_app react2ap_auv3)
  set_target_properties(react2ap_app PROPERTIES
    OUTPUT_NAME React2AP LINK_DEPENDS "$<TARGET_FILE:react2ap_auv3>;${app_files}/App.entitlements"
    MACOSX_BUNDLE_INFO_PLIST ${app_files}/App.plist)
  # Once it is notarized, it may use the microphone only with the entitlement.
  add_custom_command(TARGET react2ap_app POST_BUILD VERBATIM COMMAND
    codesign -s - -f --entitlements ${app_files}/App.entitlements $<TARGET_BUNDLE_DIR:react2ap_app>)
elseif(WIN32)
  target_sources(react2ap_window PRIVATE apps/devhost/default_device_win.cpp apps/devhost/window_win.cpp)
  target_compile_definitions(react2ap_window PRIVATE _WIN32_WINNT=0x0A00)
  target_link_libraries(react2ap_window PUBLIC comctl32 winmm)

  add_executable(react2ap_app WIN32 apps/standalone/main_win.cpp)
  target_include_directories(react2ap_app PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(react2ap_app PRIVATE react2ap_window)
  set_target_properties(react2ap_app PROPERTIES
    OUTPUT_NAME React2AP RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/standalone)
else()
  pkg_check_modules(react2ap_window_system REQUIRED IMPORTED_TARGET gtk+-3.0 x11 alsa)
  target_sources(react2ap_window PRIVATE apps/devhost/default_device_linux.cpp apps/devhost/window_linux.cpp)
  target_link_libraries(react2ap_window PUBLIC PkgConfig::react2ap_window_system Threads::Threads)

  add_executable(react2ap_app apps/standalone/main_linux.cpp)
  target_include_directories(react2ap_app PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(react2ap_app PRIVATE react2ap_window)
  set_target_properties(react2ap_app PROPERTIES
    OUTPUT_NAME React2AP RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/standalone)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT REACT2AP_SANITIZE)
  # Inside the binaries, so that they run on systems with an older libstdc++. Not in react2ap_screen: WebKitGTK
  # brings the libstdc++ of the system into it, and two copies would mix.
  foreach(target react2ap_app react2ap_clap react2ap_devhost react2ap_runner react2ap_vst3)
    target_link_options(${target} PRIVATE -static-libstdc++ -static-libgcc)
  endforeach()
endif()

# contracts/blocks.json and contracts/versions.json are generated from the C++ code. Run the
# update-contracts target after changing it; the tests fail while a committed file is out of date.
add_executable(react2ap_write_contracts tools/write_contracts.cpp)
target_link_libraries(react2ap_write_contracts PRIVATE react2ap_bridge react2ap_engine)
add_custom_target(update-contracts
  COMMAND react2ap_write_contracts ${PROJECT_SOURCE_DIR}/contracts
  VERBATIM
)

include(cmake/package.cmake)

if(REACT2AP_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
