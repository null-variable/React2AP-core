#include "engine/parameter_text.h"

#include "doctest/doctest.h"
#include "engine/parameters.h"

using namespace react2ap;

namespace {

Parameter number(const std::string& unit, double min, double max, Scale scale = {}) {
    Parameter p;
    p.unit = unit;
    p.min = min;
    p.max = max;
    p.scale = scale;
    return p;
}

}  // namespace

TEST_CASE("values on the 0 to 1 scale") {
    const auto log = number("Hz", 20, 20000, {ScaleKind::log});
    CHECK(toNormalized(log, 632.4555) == doctest::Approx(0.5));
    CHECK(fromNormalized(log, 0.5) == doctest::Approx(632.4555));
    const auto skew = number("ms", 0, 1000, {ScaleKind::skew, 100});
    CHECK(toNormalized(skew, 100) == doctest::Approx(0.5));
    CHECK(fromNormalized(skew, 0.5) == doctest::Approx(100));
    CHECK(toNormalized(number("dB", -24, 12), -6) == doctest::Approx(0.5));

    for (const auto& p : {log, skew, number("dB", -24, 12)}) {
        CHECK(fromNormalized(p, 0) == p.min);
        CHECK(fromNormalized(p, 1) == p.max);
        CHECK(toNormalized(p, p.min - 1) == 0);
        CHECK(toNormalized(p, p.max + 1) == 1);
        for (double x = 0; x <= 1; x += 0.01) CHECK(toNormalized(p, fromNormalized(p, x)) == doctest::Approx(x));
    }
}

TEST_CASE("values as text") {
    const auto hz = number("Hz", 20, 20000);
    CHECK(valueToText(hz, 440) == "440.0 Hz");
    CHECK(valueToText(hz, 1000) == "1.00 kHz");
    CHECK(valueToText(hz, 999.96) == "1.00 kHz");
    CHECK(valueToText(number("dB", -24, 12), -3) == "-3.0 dB");
    CHECK(valueToText(number("dB", -24, 12), -0.01) == "0.0 dB");
    CHECK(valueToText(number("", 0, 1), 0.5) == "0.50");

    CHECK(textToValue(hz, "1.5 kHz") == 1500);
    CHECK(textToValue(hz, " 1,5k ") == 1500);
    CHECK(textToValue(hz, "440") == 440);
    CHECK(textToValue(hz, "99999") == 20000);
    CHECK(textToValue(number("ms", 0, 5000), "2 s") == 2000);
    CHECK(textToValue(number("dB", -24, 12), "-3.0 dB") == -3);
    for (const char* text : {"", "loud", "3 dB", "1.2.3", "-", "nan", "inf"}) {
        CAPTURE(text);
        CHECK(!textToValue(hz, text));
    }
}

TEST_CASE("switches and options as text") {
    Parameter on;
    on.type = ParamType::bool_;
    CHECK(valueToText(on, 1) == "On");
    CHECK(textToValue(on, "off") == 0);
    CHECK(!textToValue(on, "maybe"));
    Parameter mode;
    mode.type = ParamType::choice;
    mode.options = {"soft", "Warm"};
    mode.max = 1;
    CHECK(valueToText(mode, 1) == "Warm");
    CHECK(textToValue(mode, "warm") == 1);
    CHECK(!textToValue(mode, "cold"));
}
