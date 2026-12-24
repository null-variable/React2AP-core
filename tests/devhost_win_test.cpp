// Runs the built development host and looks at its window from outside.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "doctest/doctest.h"
#include "graph_json.h"
#include "screen_page.h"

using namespace react2ap::test;
namespace fs = std::filesystem;

namespace {

template <typename Done>
bool waitUntil(Done&& isDone) {
    for (const auto end = GetTickCount64() + 30000; GetTickCount64() < end; Sleep(20))
        if (isDone()) return true;
    return false;
}

struct Program {
    explicit Program(const std::string& graph) {
        const auto ui = resources / "ui";
        fs::create_directories(ui);
        write(ui / "index.html", page);
        write(ui / "app.js", script);
        write(resources / "graph.json", graph);

        SECURITY_ATTRIBUTES inherited{sizeof inherited, nullptr, TRUE};
        const HANDLE out = CreateFileW((folder / "out.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherited, CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(out != INVALID_HANDLE_VALUE);
        STARTUPINFOW start{};
        start.cb = sizeof start;
        start.dwFlags = STARTF_USESTDHANDLES;
        start.hStdOutput = start.hStdError = out;
        auto command = L"\"" + fs::path(REACT2AP_DEVHOST_BINARY).make_preferred().wstring() + L"\" \"" +
                       (folder / "Plugin.clap").wstring() + L"\"";
        const bool started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &start, &process);
        CloseHandle(out);
        REQUIRE(started);
    }
    ~Program() {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
        CloseHandle(process.hProcess);
        CloseHandle(process.hThread);
        std::error_code error;
        fs::remove_all(folder, error);
    }

    static void write(const fs::path& file, const std::string& text) { std::ofstream(file, std::ios::binary) << text; }

    std::string printed() const {
        std::ifstream in(folder / "out.txt", std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }

    // The host's visible window with this title.
    HWND window(const std::wstring& title) const {
        const HWND found = FindWindowW(L"React2APDevHost", title.c_str());
        DWORD owner = 0;
        if (found) GetWindowThreadProcessId(found, &owner);
        return owner == process.dwProcessId && IsWindowVisible(found) ? found : nullptr;
    }

    fs::path folder = fs::temp_directory_path() / ("react2ap-program-" + std::to_string(GetTickCount64()));
    fs::path resources = folder / "Plugin.clap" / "Contents" / "Resources";
    PROCESS_INFORMATION process{};
};

// The size of the plugin's screen in the window, 0 without one.
SIZE screenSize(HWND window) {
    HWND screen = nullptr;
    EnumChildWindows(window, [](HWND child, LPARAM result) -> BOOL {
        wchar_t name[32]{};
        GetClassNameW(child, name, 32);
        if (std::wstring(name) != L"React2APScreen") return TRUE;
        *reinterpret_cast<HWND*>(result) = child;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&screen));
    RECT area{};
    if (screen) GetClientRect(screen, &area);
    return {area.right, area.bottom};
}

}  // namespace

TEST_CASE("the development host shows a plugin on Windows and follows its files") {
    const auto first = leveled().json();
    Program program(first);
    const bool isLoaded = waitUntil([&] { return program.printed().find(R"({"loaded":"com.vendor.myfilter"})") != std::string::npos; });
    CAPTURE(program.printed());
    REQUIRE(isLoaded);
    HWND window = nullptr;
    REQUIRE(waitUntil([&] { return (window = program.window(L"My Filter")) != nullptr; }));
    const double scale = GetDpiForWindow(window) / 96.0;
    CHECK(screenSize(window).cx == doctest::Approx(640 * scale).epsilon(0.01));
    CHECK(screenSize(window).cy == doctest::Approx(400 * scale).epsilon(0.01));

    Program::write(program.resources / "graph.json", "{");
    CHECK(waitUntil([&] { return program.printed().find(R"({"errors":[)") != std::string::npos; }));
    CHECK(program.window(L"My Filter") == window);  // The one before stays.

    Program::write(program.resources / "graph.json", replaceAll(first, "My Filter", "Other"));
    CHECK(waitUntil([&] { return program.window(L"Other") == window; }));
    CHECK(waitUntil([&] { return screenSize(window).cx > 0; }));

    PostMessageW(window, WM_CLOSE, 0, 0);
    REQUIRE(WaitForSingleObject(program.process.hProcess, 30000) == WAIT_OBJECT_0);
    DWORD code = 1;
    GetExitCodeProcess(program.process.hProcess, &code);
    CHECK(code == 0);
}
