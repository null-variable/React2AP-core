#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "clap_host.h"
#include "doctest/doctest.h"

using namespace react2ap;
using namespace react2ap::test;

TEST_CASE("the clap plugin describes itself") {
    Host host(leveled().json());
    const auto* descriptor = host.factory->get_plugin_descriptor(host.factory, 0);
    CHECK(std::string(descriptor->id) == "com.vendor.myfilter");
    CHECK(std::string(descriptor->name) == "My Filter");
    CHECK(std::string(descriptor->features[0]) == CLAP_PLUGIN_FEATURE_AUDIO_EFFECT);
    CHECK(!host.factory->get_plugin_descriptor(host.factory, 1));

    const auto* ports = host.extension<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS);
    CHECK(ports->count(host.plugin, true) == 1);
    clap_audio_port_info_t port;
    REQUIRE(ports->get(host.plugin, 0, false, &port));
    CHECK(port.channel_count == 2);
    CHECK(port.flags == CLAP_AUDIO_PORT_IS_MAIN);
    CHECK(port.in_place_pair == port.id);

    const auto* params = host.extension<clap_plugin_params_t>(CLAP_EXT_PARAMS);
    REQUIRE(params->count(host.plugin) == 3);
    clap_param_info_t info;
    REQUIRE(params->get_info(host.plugin, 0, &info));
    CHECK(info.id == hashHostId("level"));
    CHECK(info.min_value == 0);
    CHECK(info.max_value == 1);
    CHECK(info.default_value == 1);
    REQUIRE(params->get_info(host.plugin, 1, &info));
    CHECK((info.flags & CLAP_PARAM_IS_BYPASS) != 0);
    REQUIRE(params->get_info(host.plugin, 2, &info));
    CHECK((info.flags & CLAP_PARAM_IS_ENUM) != 0);
    CHECK(info.default_value == 1);
    CHECK(!params->get_info(host.plugin, 3, &info));

    char text[64];
    CHECK(params->value_to_text(host.plugin, hashHostId("level"), 0.5, text, sizeof text));
    CHECK(std::string(text) == "-30.0 dB");
    double value = 0;
    CHECK(params->text_to_value(host.plugin, hashHostId("level"), "-15 dB", &value));
    CHECK(value == doctest::Approx(0.75));
    CHECK(!params->text_to_value(host.plugin, 1, "0", &value));
}

TEST_CASE("the clap plugin follows its parameters") {
    Host host(leveled().json());
    host.activate();
    CHECK(host.run(0.5f, 512, 512).back() == 0.5f);
    CHECK(host.run(1, 4800, 480, {{100, "level", 2.0 / 3}}).back() == doctest::Approx(0.1));
    CHECK(host.value("level") == doctest::Approx(2.0 / 3));
    CHECK(host.run(1, 4800, 480, {{0, "bypass", 1}}).back() == 1);
    CHECK(host.run(0, 96000, 512).back() == 0);
    CHECK(host.status == CLAP_PROCESS_SLEEP);
    host.run(1, 512, 512);
    CHECK(host.status == CLAP_PROCESS_CONTINUE);
}

TEST_CASE("clap events do not depend on the buffer size, however many there are") {
    std::vector<ParamChange> changes;
    for (uint32_t i = 0; i < 6000; ++i) changes.push_back({i / 3, "level", 0.5 + 0.5 * std::sin(i * 0.01)});
    std::vector<float> expected;
    for (const uint32_t size : {4096u, 512u, 37u, 1u}) {
        CAPTURE(size);
        Host host(leveled().json());
        host.activate(4096);
        const auto out = host.run(1, 4096, size, changes);
        if (expected.empty()) expected = out;
        float largest = 0;
        for (size_t i = 0; i < out.size(); ++i) largest = std::max(largest, std::fabs(out[i] - expected[i]));
        CHECK(largest < 1e-5f);
    }
}

TEST_CASE("clap state") {
    std::string saved;
    {
        Host host(leveled().json());
        host.activate();
        host.run(1, 512, 512, {{0, "level", 0.25}, {0, "mode", 0}});
        saved = host.save();
    }
    Host host(leveled().json());
    CHECK(host.load(saved));
    CHECK(host.rescans == 1);
    CHECK(host.value("level") == doctest::Approx(0.25));
    CHECK(host.value("mode") == 0);
    CHECK(host.save() == saved);
    CHECK(!host.load("broken"));
    CHECK(host.value("level") == 1);
    CHECK(host.save() == "broken");
}

TEST_CASE("clap latency changes with a restart") {
    Document d;
    d.parameters = replaceAll(choiceParam("ahead", R"("1","5")", "1"), R"("automatable":true)", R"("automatable":false)");
    d.nodes = node("n", "limiter", R"("lookahead":{"param":"ahead"},"truePeak":{"const":false})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "output_main:in");
    Host host(d.json());
    REQUIRE_MESSAGE(host.logged.empty(), host.logged);
    host.activate();
    const auto* latency = host.extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY);
    const auto before = latency->get(host.plugin);
    const int changesBefore = host.latencyChanges;
    host.run(0.1f, 2048, 512, {{10, "ahead", 1}});
    CHECK(host.restarts == 1);
    CHECK(latency->get(host.plugin) == before);
    host.deactivate();
    host.activate();
    CHECK(latency->get(host.plugin) == before + 192);  // 4 ms.
    CHECK(host.latencyChanges == changesBefore + 1);
    host.run(0.1f, 512, 512);
    CHECK(host.restarts == 1);
}

TEST_CASE("a clap plugin with a damaged graph is silent and keeps its state") {
    Host host(replaceAll(leveled().json(), R"("type":"gain")", R"("type":"unknown")"));
    REQUIRE(host.plugin);
    CHECK(host.logged.find("unknown") != std::string::npos);
    host.activate();
    CHECK(host.run(1, 512, 512).back() == 0);
    CHECK(host.load("the state of a project"));
    CHECK(host.save() == "the state of a project");
}

TEST_CASE("a clap binary without a readable graph offers no plugin") { CHECK(!Host("not json").plugin); }

TEST_CASE("clap reset") {
    Document d;
    d.nodes = node("n", "delay", R"("feedback":{"const":90})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "output_main:in");
    Host host(d.json(), true);
    host.activate();
    host.run(1, 48000, 512);
    host.plugin->reset(host.plugin);
    for (const float x : host.run(0, 48000, 512)) REQUIRE(x == 0);
}
