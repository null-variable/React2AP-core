#include "engine/checksum.h"

#include <string>
#include <string_view>

#include "doctest/doctest.h"

using namespace react2ap;

namespace {
std::span<const std::byte> bytes(std::string_view text) { return std::as_bytes(std::span(text)); }
}  // namespace

TEST_CASE("crc32") {
    CHECK(crc32(bytes("")) == 0);
    CHECK(crc32(bytes("123456789")) == 0xCBF43926);
    CHECK(crc32(bytes("6789"), crc32(bytes("12345"))) == 0xCBF43926);
    CHECK(joinCrc32(crc32(bytes("12345")), crc32(bytes("6789")), 4) == 0xCBF43926);
    CHECK(joinCrc32(crc32(bytes("123456789")), 0, 0) == 0xCBF43926);
    const std::string first(1000, 'x'), second(70001, 'y');
    CHECK(joinCrc32(crc32(bytes(first)), crc32(bytes(second)), second.size()) == crc32(bytes(first + second)));
}

TEST_CASE("sha256") {
    CHECK(toHex(sha256(bytes(""))) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(toHex(sha256(bytes("abc"))) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    // 56 bytes: the length no longer fits into the first block.
    CHECK(toHex(sha256(bytes("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"))) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(toHex(sha256(bytes(std::string(1000000, 'a')))) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}
