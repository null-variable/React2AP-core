# Every dependency is pinned to a commit so that builds are reproducible.
include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)

# choc (ISC): JSON, web views, and audio and MIDI devices. Header only.
# The patch leaves out JACK, whose library every Linux system would need. PipeWire also serves ALSA.
# It also gives an error when there is no output device, where choc would use a null pointer.
# CMake may run the patch step again, so it leaves a patched source alone.
set(audio_patch ${CMAKE_CURRENT_LIST_DIR}/patches/choc-audio-devices.patch)
CPMAddPackage(
  NAME choc
  GIT_REPOSITORY https://github.com/Tracktion/choc.git
  GIT_TAG 80dac825ed75fc0d44dfe5cf79439f7b5344cbb4
  PATCH_COMMAND git apply --reverse --check ${audio_patch} || git apply ${audio_patch}
  DOWNLOAD_ONLY YES
)
add_library(react2ap_choc INTERFACE)
target_include_directories(react2ap_choc SYSTEM INTERFACE ${choc_SOURCE_DIR})

# CLAP (MIT): plugin format headers. 1.2.11
CPMAddPackage(
  NAME clap
  GIT_REPOSITORY https://github.com/free-audio/clap.git
  GIT_TAG e0657772aac32bb40ab383d9bc2e342ee77aab6a
  DOWNLOAD_ONLY YES
)
add_library(react2ap_clap_headers INTERFACE)
target_include_directories(react2ap_clap_headers SYSTEM INTERFACE ${clap_SOURCE_DIR}/include)

# VST3 SDK (MIT). 3.8.0 build 66
CPMAddPackage(
  NAME vst3sdk
  GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
  GIT_TAG 9fad9770f2ae8542ab1a548a68c1ad1ac690abe0
  GIT_SUBMODULES base cmake pluginterfaces public.sdk
  DOWNLOAD_ONLY YES
)

# AudioUnitSDK (Apache-2.0). 1.3.0, because 1.4.0 needs C++23.
if(APPLE)
  CPMAddPackage(
    NAME AudioUnitSDK
    GIT_REPOSITORY https://github.com/apple/AudioUnitSDK.git
    GIT_TAG e789bc83ddc07cbf80e7bfaf84f1ade975287400
    DOWNLOAD_ONLY YES
  )
  set(AUDIOUNIT_SDK_ROOT ${AudioUnitSDK_SOURCE_DIR})
endif()

# clap-wrapper (MIT): turns the CLAP plugin into other formats. 0.18.0
# The patch sets the main thread of the VST3 wrapper, which never does so itself. Without it, a request
# for a window size always counts as accepted, even when the host refuses.
# The AUv2 patch gives the MIDI that the wrapper sends its time and finds the port by its index.
# The AUv3 patch keeps the time of sent MIDI in hosts that only take the older kind of MIDI output.
# CMake may run the patch step again, so it leaves a patched source alone. PATCHES of CPM would undo it.
set(thread_patch ${CMAKE_CURRENT_LIST_DIR}/patches/clap-wrapper-vst3-main-thread.patch)
set(auv2_midi_patch ${CMAKE_CURRENT_LIST_DIR}/patches/clap-wrapper-auv2-midi-output.patch)
set(auv3_midi_patch ${CMAKE_CURRENT_LIST_DIR}/patches/clap-wrapper-auv3-midi-output.patch)
set(CLAP_SDK_ROOT ${clap_SOURCE_DIR})
set(VST3_SDK_ROOT ${vst3sdk_SOURCE_DIR})
CPMAddPackage(
  NAME clap_wrapper
  GIT_REPOSITORY https://github.com/free-audio/clap-wrapper.git
  GIT_TAG c3a2531a5e66572b4246fc64271e2103d0de37bb
  PATCH_COMMAND git apply --reverse --check ${thread_patch} || git apply ${thread_patch}
  COMMAND git apply --reverse --check ${auv2_midi_patch} || git apply ${auv2_midi_patch}
  COMMAND git apply --reverse --check ${auv3_midi_patch} || git apply ${auv3_midi_patch}
  EXCLUDE_FROM_ALL YES
  SYSTEM YES
)
# The entry is part of the same binary. Otherwise the wrapper searches the CLAP folders for it.
target_compile_definitions(clap-wrapper-shared-detail PRIVATE STATICALLY_LINKED_CLAP_ENTRY=1)

# pffft (BSD-like): FFT.
CPMAddPackage(
  NAME pffft
  GIT_REPOSITORY https://github.com/marton78/pffft.git
  GIT_TAG c136dfb36314058c8e2fcbca5cd5a113b083ea26
  GIT_CONFIG submodule.active=none  # Only its benchmarks need them. CPM drops an empty GIT_SUBMODULES.
  EXCLUDE_FROM_ALL YES
  SYSTEM YES
  OPTIONS "PFFFT_USE_TYPE_DOUBLE OFF" "INSTALL_PFFFT OFF" "PFFFT_BUILD_TESTS OFF" "PFFFT_BUILD_BENCHMARKS OFF"
          "PFFFT_BUILD_EXAMPLES OFF"
)

find_package(Threads REQUIRED)

# dr_libs (public domain or MIT-0): reading WAV, AIFF and FLAC files. Header only.
CPMAddPackage(
  NAME dr_libs
  GIT_REPOSITORY https://github.com/mackron/dr_libs.git
  GIT_TAG dfbebc36e7a17a0f9511798c1bd77d96f0e74413
  DOWNLOAD_ONLY YES
)
add_library(react2ap_dr_libs INTERFACE)
target_include_directories(react2ap_dr_libs SYSTEM INTERFACE ${dr_libs_SOURCE_DIR})

# r8brain (MIT): resampling. 6.5
CPMAddPackage(
  NAME r8brain
  GIT_REPOSITORY https://github.com/avaneev/r8brain-free-src.git
  GIT_TAG 3c930bf6825c0cfea4a813210c83b1a650c820b5
  DOWNLOAD_ONLY YES
)
add_library(react2ap_r8brain STATIC ${r8brain_SOURCE_DIR}/r8bbase.cpp)
target_include_directories(react2ap_r8brain SYSTEM PUBLIC ${r8brain_SOURCE_DIR})
target_link_libraries(react2ap_r8brain PUBLIC Threads::Threads)

# Signalsmith Linear (MIT): the FFT of Signalsmith Stretch. 0.6.6. Its backends of the operating system stay
# off, so that the output is the same on every platform.
CPMAddPackage(
  NAME signalsmith_linear
  GIT_REPOSITORY https://github.com/Signalsmith-Audio/linear.git
  GIT_TAG 7bb1c8f36794d6980080ce817c91f8da8fe56a66
  DOWNLOAD_ONLY YES
)

# Signalsmith Stretch (MIT): pitch shifting of mixed sound. Header only.
CPMAddPackage(
  NAME signalsmith_stretch
  GIT_REPOSITORY https://github.com/Signalsmith-Audio/signalsmith-stretch.git
  GIT_TAG 88061fd4eda56a2353c5d65c74aa3f4ccf76f9da
  GIT_CONFIG submodule.active=none  # Only its command line tool needs them.
  DOWNLOAD_ONLY YES
)
add_library(react2ap_stretch INTERFACE)
target_include_directories(react2ap_stretch SYSTEM INTERFACE
  ${signalsmith_stretch_SOURCE_DIR}/include ${signalsmith_linear_SOURCE_DIR}/include)

if(REACT2AP_BUILD_TESTS)
  # doctest (MIT): unit tests only. 2.5.3
  CPMAddPackage(
    NAME doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG 2d0a9359a60c51affe2a9bebb1be1dca47868151
    DOWNLOAD_ONLY YES
  )
  add_library(react2ap_doctest INTERFACE)
  target_include_directories(react2ap_doctest SYSTEM INTERFACE ${doctest_SOURCE_DIR})
  # Otherwise it only declares std::ostream, which is not enough for MSVC to print a shared_ptr.
  target_compile_definitions(react2ap_doctest INTERFACE DOCTEST_CONFIG_USE_STD_HEADERS)
endif()
