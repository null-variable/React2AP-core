# Every dependency is pinned to a commit so that builds are reproducible.
include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)

# choc (ISC): JSON parsing now, WebView embedding later. Header only.
CPMAddPackage(
  NAME choc
  GIT_REPOSITORY https://github.com/Tracktion/choc.git
  GIT_TAG 80dac825ed75fc0d44dfe5cf79439f7b5344cbb4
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

# pffft (BSD-like): FFT.
CPMAddPackage(
  NAME pffft
  GIT_REPOSITORY https://github.com/marton78/pffft.git
  GIT_TAG c136dfb36314058c8e2fcbca5cd5a113b083ea26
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
endif()
