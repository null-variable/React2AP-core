#include <fstream>
#include <sstream>

#include "bridge/versions.h"
#include "doctest/doctest.h"

using namespace react2ap;

TEST_CASE("contracts/versions.json is up to date") {
    std::ifstream file(REACT2AP_CONTRACTS_DIR "/versions.json", std::ios::binary);
    REQUIRE(file.good());
    std::stringstream text;
    text << file.rdbuf();
    const bool isCurrent = text.str() == versionsToJson();
    CHECK_MESSAGE(isCurrent, "Run the update-contracts target and commit the result");
}
