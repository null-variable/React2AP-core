#include "bridge/screen.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

#include "doctest/doctest.h"

using namespace react2ap;
namespace fs = std::filesystem;

namespace {

// A folder "ui" with a file next to it that the page must not reach.
struct Files {
    Files() {
        fs::create_directories(ui / "assets");
        write(folder / "secret.txt", "secret");
        write(ui / "index.html", "<p>");
        write(ui / "assets" / "app.JS", "let a;");
        write(ui / "assets" / "data.unknown", std::string("a\0b", 3));
    }
    ~Files() {
        std::error_code ignored;
        fs::remove_all(folder, ignored);
    }
    static void write(const fs::path& file, const std::string& content) {
        std::ofstream(file, std::ios::binary) << content;
    }

    const fs::path folder =
        fs::temp_directory_path() / ("react2ap-screen-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    const fs::path ui = folder / "ui";
};

}  // namespace

TEST_CASE("the screen reads the files of its folder") {
    const Files files;
    const auto index = readScreenFile(files.ui, "/");
    REQUIRE(index);
    CHECK(index->content == "<p>");
    CHECK(index->mimeType == "text/html; charset=utf-8");

    const auto script = readScreenFile(files.ui, "/assets/app.JS");
    REQUIRE(script);
    CHECK(script->mimeType == "text/javascript; charset=utf-8");

    const auto data = readScreenFile(files.ui, "/assets/data.unknown");
    REQUIRE(data);
    CHECK(data->content == std::string("a\0b", 3));
    CHECK(data->mimeType == "application/octet-stream");
}

TEST_CASE("the screen reads nothing outside its folder") {
    const Files files;
    fs::create_symlink(files.folder / "secret.txt", files.ui / "link.txt");
    fs::create_directories(files.folder / "ui-other");
    Files::write(files.folder / "ui-other" / "a.txt", "secret");
    const std::string absolute = "/" + (files.folder / "secret.txt").string();
    for (const std::string_view path :
         {std::string_view(""), std::string_view("index.html"), std::string_view("/missing.html"), std::string_view("/assets"),
          std::string_view("/../secret.txt"), std::string_view("/assets/../../secret.txt"), std::string_view("/link.txt"),
          std::string_view("/../ui-other/a.txt"), std::string_view("/..\\secret.txt"), std::string_view("/index.html\0", 12),
          std::string_view(absolute)}) {
        CAPTURE(path);
        CHECK(!readScreenFile(files.ui, path));
    }
    CHECK(!readScreenFile(files.folder / "none", "/"));
}

TEST_CASE("only web and mail addresses leave the screen") {
    for (const auto* uri : {"https://example.com", "HTTP://example.com", "mailto:a@example.com"}) CHECK(isExternalLink(uri));
    for (const auto* uri : {"", "http", "file:///etc/hosts", "javascript:alert(1)", "data:text/html,a", "react2ap://plugin/"})
        CHECK(!isExternalLink(uri));
}

TEST_CASE("the screen takes the sizes its plugin allows") {
    UiInfo ui;
    ui.width = 640;
    ui.height = 400;
    ui.resizable = false;
    CHECK(fitScreen(ui, {1000, 1000}) == ScreenSize{640, 400});

    ui.resizable = true;
    CHECK(fitScreen(ui, {1000, 300}) == ScreenSize{1000, 300});
    CHECK(fitScreen(ui, {0, 0}) == ScreenSize{1, 1});

    ui.aspectRatio = {{16, 10}};
    CHECK(fitScreen(ui, {1600, 2000}) == ScreenSize{1600, 1000});
    CHECK(fitScreen(ui, {2000, 1000}) == ScreenSize{1600, 1000});
    for (uint32_t width = 1; width < 900; width += 7)
        for (uint32_t height = 1; height < 900; height += 11) {
            const auto size = fitScreen(ui, {width, height});
            REQUIRE(size.width <= width);
            REQUIRE(size.height <= height);
            REQUIRE(fitScreen(ui, size) == size);
        }
}

TEST_CASE("only http addresses of this computer have a local origin") {
    CHECK(localOrigin("http://127.0.0.1:5173/") == "http://127.0.0.1:5173");
    CHECK(localOrigin("HTTP://LocalHost:5173?a#b") == "http://localhost:5173");
    CHECK(localOrigin("http://[::1]:5173/a/b") == "http://[::1]:5173");
    CHECK(localOrigin("http://localhost:80/") == "http://localhost");
    CHECK(localOrigin("http://localhost") == "http://localhost");
    for (const auto* uri : {"", "https://127.0.0.1:5173/", "http://example.com/", "http://127.0.0.1.example.com/",
                            "http://127.0.0.1@example.com/", "http://127.0.0.1:1@example.com/", "http://localhost:/",
                            "http://localhost:123456/", "http://localhost\\@example.com/", "react2ap://plugin/"}) {
        CAPTURE(uri);
        CHECK(!localOrigin(uri));
    }
}

TEST_CASE("a development server is read from dev.json") {
    const Files files;
    CHECK(!readDevServer(files.folder));
    const auto read = [&](const std::string& json) {
        Files::write(files.folder / "dev.json", json);
        return readDevServer(files.folder);
    };
    CHECK(read(R"({"url":"http://127.0.0.1:5173/"})") == "http://127.0.0.1:5173/");
    for (const auto* json : {"", "{", "[]", "{}", R"({"url":1})", R"({"url":"http://example.com/"})"}) {
        CAPTURE(json);
        CHECK(!read(json));
    }
}
