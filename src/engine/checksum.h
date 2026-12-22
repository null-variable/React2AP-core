// CRC-32 (IEEE) and SHA-256, as the state file format uses them.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace react2ap {

// Continues from the checksum of the bytes before.
uint32_t crc32(std::span<const std::byte> data, uint32_t before = 0);
// The checksum of two parts in a row, from their own checksums and the length of the second.
uint32_t joinCrc32(uint32_t first, uint32_t second, uint64_t secondLength);

using Sha256 = std::array<uint8_t, 32>;

Sha256 sha256(std::span<const std::byte> data);
std::string toHex(const Sha256& hash);

}  // namespace react2ap
