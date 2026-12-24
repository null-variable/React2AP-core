// Opens the window of the built plugin with a real page in it.
#include <fstream>
#include <string>
#include <vector>

#include "clap_host.h"
#include "doctest/doctest.h"
#include "formats/clap_plugin.h"
#include "screen_page.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

// Handles messages until `isDone`, for 30 seconds at most by default.
template <typename Done>
bool runUntil(Done&& isDone, ULONGLONG seconds = 30) {
    for (const auto end = GetTickCount64() + seconds * 1000; GetTickCount64() < end;) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (isDone()) return true;
        Sleep(10);
    }
    return false;
}

struct Window {
    explicit Window(Host& newHost) : host(newHost), gui(host.extension<clap_plugin_gui_t>(CLAP_EXT_GUI)) {
        const auto ui = host.folder / "Contents" / "Resources" / "ui";
        fs::create_directories(ui);
        std::ofstream(ui / "index.html", std::ios::binary) << page;
        std::ofstream(ui / "app.js", std::ios::binary) << script;
        window = CreateWindowExW(0, L"STATIC", L"Test", WS_OVERLAPPEDWINDOW, 0, 0, 800, 600, nullptr, nullptr, nullptr, nullptr);
        REQUIRE(window);
        ShowWindow(window, SW_SHOWNOACTIVATE);
    }
    ~Window() {
        gui->destroy(host.plugin);
        DestroyWindow(window);
    }

    bool open() {
        clap_window_t parent{};
        parent.api = CLAP_WINDOW_API_WIN32;
        parent.win32 = window;
        return gui->create(host.plugin, CLAP_WINDOW_API_WIN32, false) && gui->set_scale(host.plugin, 1) &&
               gui->set_parent(host.plugin, &parent) && gui->show(host.plugin);
    }

    SIZE shown() const {
        RECT area{};
        GetClientRect(GetWindow(window, GW_CHILD), &area);
        return {area.right, area.bottom};
    }

    Host& host;
    const clap_plugin_gui_t* gui;
    HWND window;
};

// The visible file dialog of this process.
HWND findDialog() {
    HWND found = nullptr;
    EnumWindows([](HWND window, LPARAM result) -> BOOL {
        DWORD process = 0;
        wchar_t name[16]{};
        GetWindowThreadProcessId(window, &process);
        GetClassNameW(window, name, 16);
        if (process != GetCurrentProcessId() || !IsWindowVisible(window) || std::wstring(name) != L"#32770") return TRUE;
        *reinterpret_cast<HWND*>(result) = window;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}

// The title of a window and the classes and texts of what is in it.
std::string describe(HWND window) {
    std::string list;
    const auto add = [](HWND part, LPARAM result) -> BOOL {
        char name[64]{}, text[200]{};
        GetClassNameA(part, name, 64);
        wchar_t wide[200]{};
        InternalGetWindowText(part, wide, 200);
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, 199, nullptr, nullptr);
        auto& out = *reinterpret_cast<std::string*>(result);
        if (out.size() < 1500) out += std::string(name) + "='" + text + "'" + (IsWindowEnabled(part) ? " " : "(disabled) ");
        return TRUE;
    };
    if (!window) return list;
    add(window, reinterpret_cast<LPARAM>(&list));
    EnumChildWindows(window, add, reinterpret_cast<LPARAM>(&list));
    return list;
}

// The windows of this process, to tell why a dialog was not found.
std::string listWindows() {
    std::string list;
    EnumWindows([](HWND window, LPARAM result) -> BOOL {
        DWORD process = 0;
        char name[64]{};
        GetWindowThreadProcessId(window, &process);
        GetClassNameA(window, name, 64);
        if (process == GetCurrentProcessId())
            *reinterpret_cast<std::string*>(result) += std::string(name) + (IsWindowVisible(window) ? " (visible), " : ", ");
        return TRUE;
    }, reinterpret_cast<LPARAM>(&list));
    return list;
}

}  // namespace

TEST_CASE("the plugin's window shows its page on Windows") {
    Host host(leveled().json());
    Window window(host);
    REQUIRE(window.open());
    std::string saved;
    REQUIRE(runUntil([&] {
        saved = host.save();
        return saved.find("done|") != std::string::npos;
    }));
    // Missing files and files outside of the folder are refused, and the frame did not load.
    CHECK_MESSAGE(saved.find("done|true|true|false|") != std::string::npos, saved);
    CHECK(host.value("level") == doctest::Approx(0.5));
}

TEST_CASE("the plugin's window follows the scale of the display") {
    Host host(replaceAll(leveled().json(), R"("aspectRatio":null)", R"("aspectRatio":[16,10])"));
    Window window(host);
    const auto* gui = window.gui;
    CHECK(gui->is_api_supported(host.plugin, CLAP_WINDOW_API_WIN32, false));
    CHECK(!gui->is_api_supported(host.plugin, CLAP_WINDOW_API_WIN32, true));
    REQUIRE(window.open());
    uint32_t width = 0, height = 0;
    REQUIRE(gui->get_size(host.plugin, &width, &height));
    CHECK(width == 640);
    CHECK(height == 400);
    CHECK(window.shown().cx == 640);

    CHECK(gui->set_scale(host.plugin, 1.5));
    REQUIRE(gui->get_size(host.plugin, &width, &height));
    CHECK(width == 960);
    CHECK(height == 600);
    CHECK(window.shown().cx == 960);
    CHECK(gui->set_size(host.plugin, 1200, 750));
    CHECK(window.shown().cx == 1200);
    CHECK(window.shown().cy == 750);
    CHECK(!gui->set_size(host.plugin, 1200, 1500));
}

TEST_CASE("the plugin opens and closes the file dialog of Windows") {
    auto document = leveled();
    document.resources = R"({"id":"room","kind":"impulse","default":null,"userSelectable":true})";
    Host host(document.json());
    Window window(host);
    const auto* calls = host.extension<ScreenExtension>(screenExtension);
    REQUIRE(window.open());
    std::vector<std::string> answers;
    REQUIRE(calls->open(host.plugin, &answers, [](void* context, const char* text, size_t size) {
        static_cast<std::vector<std::string>*>(context)->emplace_back(text, size);
    }));
    const auto say = [&](const std::string& text) { calls->receive(host.plugin, text.data(), text.size()); };
    const auto choose = [&](int req) {
        say(R"({"v":1,"t":"call","req":)" + std::to_string(req) + R"(,"method":"resource.choose","args":{"id":"room"}})");
    };
    const auto has = [&](const std::string& part) {
        for (const auto& answer : answers)
            if (answer.find(part) != std::string::npos) return true;
        return false;
    };
    say(R"({"v":1,"t":"ready","protocol":"1.0","sdk":"1.0.0"})");

    const auto seen = [&] {
        std::string text = "windows: " + listWindows() + "answers:";
        for (const auto& answer : answers) text += " " + answer.substr(0, 200);
        return text;
    };

    // How long each step takes, and whether the thread of the dialog handles messages.
    const auto begin = GetTickCount64();
    const auto log = [&](const std::string& step) {
        const HWND dialog = findDialog();
        DWORD_PTR result = 0;
        const bool answers = dialog && SendMessageTimeoutW(dialog, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 1000, &result) != 0;
        const std::string text = step + " after " + std::to_string(GetTickCount64() - begin) + " ms, dialog " +
                                 (dialog ? "open" : "closed") + (answers ? ", answers: " : ", no answer: ") + describe(dialog);
        MESSAGE(text);
    };

    choose(1);
    REQUIRE_MESSAGE(runUntil([] { return findDialog() != nullptr; }, 20), seen());
    log("shown");
    PostMessageW(findDialog(), WM_COMMAND, IDCANCEL, 0);
    CHECK(runUntil([&] { return has(R"("req":1,"value":null)"); }, 20));
    log("cancelled");
    CHECK(runUntil([] { return findDialog() == nullptr; }));

    // Closing the window closes the dialog, and nobody gets an answer.
    choose(2);
    REQUIRE_MESSAGE(runUntil([] { return findDialog() != nullptr; }, 20), seen());
    log("shown again");
    window.gui->destroy(host.plugin);
    CHECK(runUntil([] { return findDialog() == nullptr; }, 20));
    log("closed");
    CHECK(!has(R"("req":2)"));
}
