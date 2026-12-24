// Paths as UTF-8, and reading and writing whole files.
#pragma once

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace react2ap {

inline std::string toUtf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

inline std::filesystem::path fromUtf8(const std::string& text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

// Empty when there is no such file or it cannot be read.
inline std::optional<std::vector<std::byte>> readBytes(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return {};
    const auto size = std::filesystem::file_size(path, error);
    if (error) return {};
    std::ifstream in(path, std::ios::binary);
    std::vector<std::byte> bytes(static_cast<size_t>(size));
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    if (!in) return {};
    return bytes;
}

// Writes a second file first, so that a failure, which gives false, leaves the old one as it was.
bool replaceFile(const std::filesystem::path& file, std::span<const std::byte> bytes);

// Empty when it is unknown.
std::filesystem::path homeFolder();

}  // namespace react2ap
