#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>

#include "doctest/doctest.h"
#include "engine/catalog.h"

using namespace react2ap;

TEST_CASE("contracts/blocks.json is up to date") {
    std::ifstream file(REACT2AP_CONTRACTS_DIR "/blocks.json", std::ios::binary);
    REQUIRE(file.good());
    std::stringstream text;
    text << file.rdbuf();
    const bool isCurrent = text.str() == catalogToJson();
    CHECK_MESSAGE(isCurrent, "Run the update-contracts target and commit the result");
}

TEST_CASE("every block spec is consistent") {
    std::set<std::string> blockNames;
    for (const auto& block : blockCatalog()) {
        CAPTURE(block.name);
        CHECK(blockNames.insert(block.name).second);
        CHECK_FALSE(block.versions.empty());

        std::set<std::string> settingNames;
        for (const auto& s : block.settings) {
            CAPTURE(s.name);
            CHECK(settingNames.insert(s.name).second);
            if (s.kind == SettingKind::float_ || s.kind == SettingKind::int_) {
                CHECK(s.min < s.max);
                if (s.scale.kind == ScaleKind::log) CHECK(s.min > 0);
                if (s.defaultValue) {
                    CHECK(std::get<double>(*s.defaultValue) >= s.min);
                    CHECK(std::get<double>(*s.defaultValue) <= s.max);
                }
            }
            if (s.kind == SettingKind::choice)
                CHECK(std::count(s.options.begin(), s.options.end(), std::get<std::string>(*s.defaultValue)) == 1);
            if (s.accepts & acceptsBeats) CHECK((s.unit == "ms" || s.unit == "Hz"));
            if (s.accepts & acceptsMod) CHECK(s.kind == SettingKind::float_);
            if (s.changesLatency) CHECK((s.accepts & acceptsMod) == 0);
            if (s.minCount > 0) CHECK_FALSE(block.countSetting.empty());
        }
        if (!block.countSetting.empty()) {
            const auto* count = block.findSetting(block.countSetting);
            REQUIRE(count);
            CHECK(count->accepts == acceptsConst);
        }
    }
}
