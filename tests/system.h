// What the tests need from the operating system: libraries, the environment and exit codes.
#pragma once

#include <cstdlib>
#include <filesystem>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <sys/wait.h>
#endif

namespace react2ap::test {

// AddressSanitizer keeps the globals of an unloaded library registered, and then takes the library for
// a second definition of itself when it is loaded again. The other builds do unload it.
#if defined(__SANITIZE_ADDRESS__)
inline constexpr bool keepsLibraries = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
inline constexpr bool keepsLibraries = true;
#else
inline constexpr bool keepsLibraries = false;
#endif
#else
inline constexpr bool keepsLibraries = false;
#endif

#if defined(_WIN32)

inline constexpr const char* homeVariable = "USERPROFILE";

// Null when it cannot be loaded, with the reason in `problem`.
inline void* openLibrary(const std::filesystem::path& path, std::string& problem) {
    auto native = path;
    const HMODULE library = LoadLibraryW(native.make_preferred().c_str());
    if (!library) problem = "LoadLibrary failed with error " + std::to_string(GetLastError());
    return library;
}

inline void* findSymbol(void* library, const char* name) {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
}

inline void closeLibrary(void* library) { FreeLibrary(static_cast<HMODULE>(library)); }

inline void setVariable(const char* name, const std::string& value) { SetEnvironmentVariableA(name, value.c_str()); }

// Returns the exit code, or -1 when the command did not end by itself.
inline int runCommand(const std::string& command) {
    return std::system(("\"" + command + "\"").c_str());  // cmd.exe takes the outer quotes off.
}

#else

inline constexpr const char* homeVariable = "HOME";

// Null when it cannot be loaded, with the reason in `problem`.
inline void* openLibrary(const std::filesystem::path& path, std::string& problem) {
    void* library = dlopen(path.c_str(), RTLD_LOCAL | RTLD_NOW | (keepsLibraries ? RTLD_NODELETE : 0));
    if (!library) problem = dlerror();
    return library;
}

inline void* findSymbol(void* library, const char* name) { return dlsym(library, name); }

inline void closeLibrary(void* library) { dlclose(library); }

inline void setVariable(const char* name, const std::string& value) { setenv(name, value.c_str(), 1); }

// Returns the exit code, or -1 when the command did not end by itself.
inline int runCommand(const std::string& command) {
    const int status = std::system(command.c_str());
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

#endif

}  // namespace react2ap::test
