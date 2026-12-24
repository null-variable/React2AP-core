#include "platform/files.h"

#include <cstdlib>
#include <random>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace react2ap {

namespace fs = std::filesystem;

bool replaceFile(const fs::path& file, std::span<const std::byte> bytes) {
    std::error_code error;
    const auto draft = file.parent_path() / (".draft-" + std::to_string(std::random_device{}()));
    std::ofstream out(draft, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (out) fs::rename(draft, file, error);
    if (out && !error) return true;
    fs::remove(draft, error);
    return false;
}

fs::path homeFolder() {
#if defined(_WIN32)
    // Not getenv, which loses the letters that the system's code page does not have.
    std::wstring home(GetEnvironmentVariableW(L"USERPROFILE", nullptr, 0), L'\0');
    home.resize(GetEnvironmentVariableW(L"USERPROFILE", home.data(), static_cast<DWORD>(home.size())));
    return home;
#else
    const char* home = std::getenv("HOME");
    return home ? home : "";
#endif
}

}  // namespace react2ap
