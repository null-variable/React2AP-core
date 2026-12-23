#include "platform/handoff.h"

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <thread>

using namespace react2ap;

TEST_CASE("the latest value stays until there is a newer one") {
    Latest<int> latest;
    CHECK(latest.read() == 0);
    latest.write(1);
    CHECK(latest.read() == 1);
    CHECK(latest.read() == 1);
    latest.write(2);
    latest.write(3);
    latest.write(4);
    CHECK(latest.read() == 4);
    CHECK(latest.read() == 4);
}

TEST_CASE("the latest value is whole and never older than the one before") {
    constexpr int64_t last = 200000;
    Latest<std::array<int64_t, 8>> latest;
    std::thread writer([&] {
        for (int64_t i = 1; i <= last; ++i) {
            std::array<int64_t, 8> value;
            value.fill(i);
            latest.write(value);
        }
    });
    bool isWhole = true, isInOrder = true;
    for (int64_t before = 0; before < last && isWhole && isInOrder;) {
        const auto& value = latest.read();
        for (const auto part : value) isWhole = isWhole && part == value[0];
        isInOrder = value[0] >= before;
        before = value[0];
    }
    writer.join();
    CHECK(isWhole);
    CHECK(isInOrder);
}
