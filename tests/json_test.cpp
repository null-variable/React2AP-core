#include "engine/json.h"

#include <doctest/doctest.h>

using namespace react2ap;

TEST_CASE("numbers may have a plus sign in the exponent") {
    std::string message;
    const auto parsed = parseJson(R"({"a": 1e+21, "b": [2.5E+3, -1e+2, 1e-7], "1e+2": "\"1e+21"})", message);
    REQUIRE_MESSAGE(parsed, message);
    const auto root = parsed->getView();
    CHECK(root["a"].getWithDefault<double>(0) == 1e21);
    CHECK(root["b"][0].getWithDefault<double>(0) == 2500);
    CHECK(root["b"][1].getWithDefault<double>(0) == -100);
    CHECK(root["b"][2].getWithDefault<double>(0) == 1e-7);
    // Text stays as it is.
    CHECK(root["1e+2"].getString() == "\"1e+21");
}

TEST_CASE("a plus sign anywhere else is an error") {
    for (const auto* text : {R"({"a": +1})", R"({"a": 1+2})", R"({"a": 1e+})", R"({"a": 1e++2})", R"({"a": 1e+-2})"}) {
        CAPTURE(text);
        std::string message;
        CHECK_FALSE(parseJson(text, message));
        CHECK(message.starts_with("Invalid JSON"));
    }
}
