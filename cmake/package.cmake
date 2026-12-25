# Assembles the contents of the engine package that the SDK installs, in `package/` of the build folder.
# It comes without a package.json, which belongs to the repository of the SDK.
set(notice "React2AP engine\n\nThe programs and plugins in this package contain the following software.\n")

function(add_notice name text)
  string(REPEAT "=" 80 line)
  string(STRIP "${text}" text)
  set(notice "${notice}\n${line}\n${name}\n${line}\n\n${text}\n" PARENT_SCOPE)
endfunction()

# The part of a source file from `start` up to `end`, for code without a licence file of its own.
function(read_header out file start end)
  file(READ ${file} text)
  string(FIND "${text}" "${start}" from)
  if(from EQUAL -1)
    message(FATAL_ERROR "${file} has no notice that starts with '${start}'")
  endif()
  string(SUBSTRING "${text}" ${from} -1 text)
  string(FIND "${text}" "${end}" length)
  if(length EQUAL -1)
    message(FATAL_ERROR "The notice in ${file} does not end with '${end}'")
  endif()
  string(SUBSTRING "${text}" 0 ${length} text)
  set(${out} "${text}" PARENT_SCOPE)
endfunction()

set(licences
    "choc|${choc_SOURCE_DIR}/LICENSE.md"
    "CLAP|${clap_SOURCE_DIR}/LICENSE"
    "clap-wrapper|${clap_wrapper_SOURCE_DIR}/LICENSE"
    "VST 3 SDK|${vst3sdk_SOURCE_DIR}/LICENSE.txt"
    "PFFFT|${pffft_SOURCE_DIR}/LICENSE.txt"
    "dr_libs|${dr_libs_SOURCE_DIR}/LICENSE"
    "r8brain-free-src|${r8brain_SOURCE_DIR}/LICENSE"
    "Signalsmith Stretch|${signalsmith_stretch_SOURCE_DIR}/LICENSE.txt"
    "Signalsmith Linear|${signalsmith_linear_SOURCE_DIR}/LICENSE.txt")
if(APPLE)
  list(APPEND licences "AudioUnitSDK|${AudioUnitSDK_SOURCE_DIR}/LICENSE.txt")
endif()
foreach(entry IN LISTS licences)
  string(REPLACE "|" ";" entry "${entry}")
  list(GET entry 0 name)
  list(GET entry 1 file)
  file(READ ${file} text)
  add_notice("${name}" "${text}")
endforeach()
read_header(text ${r8brain_SOURCE_DIR}/fft4g.h "Functions from the FFT package by" "\n *\n")
add_notice("FFT package by Takuya Ooura, in r8brain-free-src" "${text}")
read_header(text ${clap_wrapper_SOURCE_DIR}/libs/fmt/fmt/format.h "Copyright (c)" "*/")
add_notice("{fmt}, in clap-wrapper" "${text}")
set(rtaudio ${choc_SOURCE_DIR}/choc/audio/io/rtaudio)
read_header(text ${rtaudio}/RtAudio.h "Copyright (c)" "*/")
add_notice("RtAudio, in choc" "${text}")
read_header(text ${rtaudio}/RtMidi.h "Copyright (c)" "*/")
add_notice("RtMidi, in choc" "${text}")
if(WIN32)
  read_header(text ${choc_SOURCE_DIR}/choc/gui/choc_WebView.h
    "Microsoft WebView2Loader.dll redistributable file license:" ")\"")
  add_notice("WebView2Loader, in choc" "${text}")
endif()
file(WRITE ${PROJECT_BINARY_DIR}/NOTICE "${notice}")

set(package ${PROJECT_BINARY_DIR}/package)
set(programs react2ap_runner react2ap_devhost)
if(NOT APPLE AND NOT WIN32)
  list(APPEND programs react2ap_screen)
endif()
set(program_files)
foreach(program ${programs})
  list(APPEND program_files $<TARGET_FILE:${program}>)
endforeach()
set(plugin_targets react2ap_clap react2ap_vst3 react2ap_app)
set(plugin_folders React2AP.vst3)
set(plugin_copies)
if(APPLE)
  list(APPEND plugin_targets react2ap_auv2)
  list(APPEND plugin_folders React2AP.clap React2AP.component React2AP.app)
else()  # A CLAP plugin and the app are single files here.
  list(APPEND plugin_copies COMMAND ${CMAKE_COMMAND} -E copy
    $<TARGET_FILE:react2ap_clap> $<TARGET_FILE:react2ap_app> ${package}/plugins)
endif()
foreach(plugin ${plugin_folders})
  list(APPEND plugin_copies
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_BINARY_DIR}/${plugin} ${package}/plugins/${plugin})
endforeach()
add_custom_target(engine-package
  COMMAND ${CMAKE_COMMAND} -E rm -rf ${package}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${package}/bin ${package}/plugins
  COMMAND ${CMAKE_COMMAND} -E copy ${program_files} ${package}/bin
  ${plugin_copies}
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_SOURCE_DIR}/contracts ${package}/contracts
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_SOURCE_DIR}/include ${package}/include
  COMMAND ${CMAKE_COMMAND} -E copy ${PROJECT_BINARY_DIR}/NOTICE ${PROJECT_SOURCE_DIR}/LICENSE ${package}
  DEPENDS ${programs} ${plugin_targets}
  VERBATIM
)
