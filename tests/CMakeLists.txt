# The SDK code that hosts use to load a bundle.
set(vst3_hosting ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/hosting)
add_library(react2ap_vst3_hosting STATIC
  ${vst3_hosting}/eventlist.cpp
  ${vst3_hosting}/hostclasses.cpp
  ${vst3_hosting}/module.cpp
  ${vst3_hosting}/parameterchanges.cpp
  ${vst3_hosting}/pluginterfacesupport.cpp
)
if(APPLE)
  target_sources(react2ap_vst3_hosting PRIVATE ${vst3_hosting}/module_mac.mm)
  set_source_files_properties(${vst3_hosting}/module_mac.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
  target_link_libraries(react2ap_vst3_hosting PUBLIC "-framework Cocoa")
elseif(WIN32)
  target_sources(react2ap_vst3_hosting PRIVATE ${vst3_hosting}/module_win32.cpp)
  target_compile_options(react2ap_vst3_hosting PRIVATE /Zc:__cplusplus)  # The SDK looks for C++20 with it.
else()
  target_sources(react2ap_vst3_hosting PRIVATE ${vst3_hosting}/module_linux.cpp)
endif()
target_link_libraries(react2ap_vst3_hosting PUBLIC base-sdk-vst3 ${CMAKE_DL_LIBS})

add_executable(react2ap_tests
  main.cpp
  block_checks_test.cpp
  bridge_test.cpp
  catalog_test.cpp
  checksum_test.cpp
  clap_test.cpp
  devhost_test.cpp
  engine_test.cpp
  filter_design_test.cpp
  granular_test.cpp
  graph_test.cpp
  halfband_test.cpp
  handoff_test.cpp
  impulse_test.cpp
  json_test.cpp
  midi_blocks_test.cpp
  modulation_effects_test.cpp
  modulation_test.cpp
  own_blocks_test.cpp
  parameter_text_test.cpp
  partitioned_convolver_test.cpp
  pitch_detector_test.cpp
  pitch_shift_test.cpp
  runner_test.cpp
  screen_test.cpp
  session_test.cpp
  spectral_test.cpp
  state_test.cpp
  versions_test.cpp
  vocoder_test.cpp
  voices_test.cpp
  vst3_test.cpp
  wavetable_test.cpp
)
target_link_libraries(react2ap_tests PRIVATE react2ap_hosting react2ap_rendering react2ap_bridge react2ap_engine react2ap_clap_headers react2ap_doctest
  react2ap_vst3_hosting ${CMAKE_DL_LIBS})
add_dependencies(react2ap_tests react2ap_clap react2ap_runner react2ap_vst3)
if(APPLE)
  target_sources(react2ap_tests PRIVATE auv2_test.mm test_view.mm web_screen_test.mm)
  target_link_libraries(react2ap_tests PRIVATE "-framework AppKit" "-framework AudioToolbox" "-framework CoreFoundation")
  add_dependencies(react2ap_tests react2ap_auv2)
  target_compile_definitions(react2ap_tests PRIVATE REACT2AP_AUV2_BINARY="$<TARGET_FILE:react2ap_auv2>")

  # The extension itself is a program, which cannot be loaded into the tests.
  add_library(react2ap_auv3_module MODULE)
  target_link_libraries(react2ap_auv3_module PRIVATE react2ap_auv3_objects react2ap_wrapped_entry)
  set_target_properties(react2ap_auv3_module PROPERTIES BUNDLE ON LINKER_LANGUAGE CXX)
  target_sources(react2ap_tests PRIVATE auv3_test.mm)
  set_source_files_properties(auv3_test.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
  target_link_libraries(react2ap_tests PRIVATE "-framework AVFoundation" "-framework CoreAudioKit")
  add_dependencies(react2ap_tests react2ap_auv3_module)
  target_compile_definitions(react2ap_tests PRIVATE REACT2AP_AUV3_BINARY="$<TARGET_FILE:react2ap_auv3_module>")
endif()
if(WIN32)
  target_sources(react2ap_tests PRIVATE devhost_win_test.cpp web_screen_win_test.cpp)
  add_dependencies(react2ap_tests react2ap_app react2ap_devhost)
  target_compile_definitions(react2ap_tests PRIVATE
    _WIN32_WINNT=0x0A00 REACT2AP_APP_BINARY="$<TARGET_FILE:react2ap_app>"
    REACT2AP_DEVHOST_BINARY="$<TARGET_FILE:react2ap_devhost>")
endif()
if(NOT APPLE AND NOT WIN32)
  target_sources(react2ap_tests PRIVATE devhost_linux_test.cpp web_screen_linux_test.cpp)
  target_link_libraries(react2ap_tests PRIVATE X11 Xtst)
  add_dependencies(react2ap_tests react2ap_app react2ap_devhost react2ap_screen)
  target_compile_definitions(react2ap_tests PRIVATE
    REACT2AP_APP_BINARY="$<TARGET_FILE:react2ap_app>"
    REACT2AP_DEVHOST_BINARY="$<TARGET_FILE:react2ap_devhost>"
    REACT2AP_SCREEN_BINARY="$<TARGET_FILE:react2ap_screen>")
endif()
target_include_directories(react2ap_tests PRIVATE . ${PROJECT_SOURCE_DIR})
target_compile_definitions(react2ap_tests PRIVATE
  REACT2AP_CONTRACTS_DIR="${PROJECT_SOURCE_DIR}/contracts"
  REACT2AP_CLAP_BINARY="$<TARGET_FILE:react2ap_clap>"
  REACT2AP_VST3_BINARY="$<TARGET_FILE:react2ap_vst3>"
  REACT2AP_RUNNER_BINARY="$<TARGET_FILE:react2ap_runner>"
  REACT2AP_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")
add_test(NAME react2ap_tests COMMAND react2ap_tests)

# Libraries as plugin developers build them, which only see the public headers.
add_library(react2ap_own_blocks MODULE own_blocks/blocks.cpp)
add_library(react2ap_other_interface MODULE own_blocks/refused.c)
target_compile_definitions(react2ap_other_interface PRIVATE OTHER_INTERFACE)
add_library(react2ap_bad_blocks MODULE own_blocks/refused.c)
foreach(library own_blocks other_interface bad_blocks)
  target_include_directories(react2ap_${library} PRIVATE ${PROJECT_SOURCE_DIR}/include)
  target_link_libraries(react2ap_${library} PRIVATE react2ap_options)
  add_dependencies(react2ap_tests react2ap_${library})
endforeach()
target_compile_definitions(react2ap_tests PRIVATE
  REACT2AP_OWN_BLOCKS="$<TARGET_FILE:react2ap_own_blocks>"
  REACT2AP_OTHER_INTERFACE="$<TARGET_FILE:react2ap_other_interface>"
  REACT2AP_BAD_BLOCKS="$<TARGET_FILE:react2ap_bad_blocks>")

# Only for a block version that is new: released versions must keep their sound.
add_custom_target(update-golden
  COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_SOURCE_DIR}/golden
  COMMAND ${CMAKE_COMMAND} -E env REACT2AP_UPDATE_GOLDEN=1 $<TARGET_FILE:react2ap_tests> "--test-case=golden files"
  VERBATIM)

# Readers of data from outside. The ordinary tests run each target on the files in fuzz/inputs, which also
# keep every input that has crashed one. Not on Windows, where the target for messages could write presets.
if(NOT WIN32)
  foreach(name graph message sound state)
    add_executable(react2ap_fuzz_${name} fuzz/${name}.cpp)
    target_link_libraries(react2ap_fuzz_${name} PRIVATE react2ap_bridge react2ap_engine)
    target_include_directories(react2ap_fuzz_${name} PRIVATE .)
    set(inputs ${CMAKE_CURRENT_SOURCE_DIR}/fuzz/inputs/${name})
    if(REACT2AP_FUZZ)
      target_link_options(react2ap_fuzz_${name} PRIVATE -fsanitize=fuzzer)
      add_test(NAME react2ap_fuzz_${name} COMMAND react2ap_fuzz_${name} -runs=0 ${inputs})
    else()
      target_sources(react2ap_fuzz_${name} PRIVATE fuzz/replay.cpp)
      add_test(NAME react2ap_fuzz_${name} COMMAND react2ap_fuzz_${name} ${inputs})
    endif()
  endforeach()
endif()

# Not a test: the result only means something in a release build on a quiet machine.
add_executable(react2ap_bench bench/bench.cpp)
target_link_libraries(react2ap_bench PRIVATE react2ap_engine)
target_include_directories(react2ap_bench PRIVATE .)
