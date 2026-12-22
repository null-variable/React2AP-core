add_executable(react2ap_tests
  main.cpp
  block_checks_test.cpp
  catalog_test.cpp
  checksum_test.cpp
  clap_test.cpp
  engine_test.cpp
  filter_design_test.cpp
  graph_test.cpp
  halfband_test.cpp
  impulse_test.cpp
  parameter_text_test.cpp
  partitioned_convolver_test.cpp
  session_test.cpp
  state_test.cpp
)
target_link_libraries(react2ap_tests PRIVATE react2ap_engine react2ap_clap_headers react2ap_doctest ${CMAKE_DL_LIBS})
add_dependencies(react2ap_tests react2ap_clap)
target_include_directories(react2ap_tests PRIVATE .)
target_compile_definitions(react2ap_tests PRIVATE
  REACT2AP_CONTRACTS_DIR="${PROJECT_SOURCE_DIR}/contracts"
  REACT2AP_CLAP_BINARY="$<TARGET_FILE:react2ap_clap>"
  REACT2AP_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")
add_test(NAME react2ap_tests COMMAND react2ap_tests)

# Only for a block version that is new: released versions must keep their sound.
add_custom_target(update-golden
  COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_SOURCE_DIR}/golden
  COMMAND ${CMAKE_COMMAND} -E env REACT2AP_UPDATE_GOLDEN=1 $<TARGET_FILE:react2ap_tests> "--test-case=golden files"
  VERBATIM)

# Not a test: the result only means something in a release build on a quiet machine.
add_executable(react2ap_bench bench/bench.cpp)
target_link_libraries(react2ap_bench PRIVATE react2ap_engine)
target_include_directories(react2ap_bench PRIVATE .)
