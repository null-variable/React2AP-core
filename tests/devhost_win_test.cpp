// Runs the built development host and the app of a plugin, and looks at their windows from outside.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "clap_host.h"
#include "doctest/doctest.h"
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
    explicit Program(const std::string& graph, bool isApp = false)
        : resources(isApp ? folder / "Resources" : folder / "Plugin.clap" / "Contents" / "Resources") {
        const auto ui = resources / "ui";
        fs::create_directories(ui);
        write(ui / "index.html", page);
        write(ui / "app.js", script);
        write(resources / "graph.json", graph);
        const auto quoted = [](fs::path path) { return L"\"" + path.make_preferred().wstring() + L"\""; };
        if (isApp) {
            fs::copy_file(REACT2AP_APP_BINARY, folder / "My Filter.exe");
            command = quoted(folder / "My Filter.exe");
        } else {
            command = quoted(REACT2AP_DEVHOST_BINARY) + L" " + quoted(folder / "Plugin.clap");
        }
    }
    ~Program() {
        if (process.hProcess) {
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
            forget();
        }
        std::error_code error;
        fs::remove_all(folder, error);
    }

    void start() {
        SECURITY_ATTRIBUTES inherited{sizeof inherited, nullptr, TRUE};
        const HANDLE out = CreateFileW((folder / "out.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherited, CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(out != INVALID_HANDLE_VALUE);
        STARTUPINFOW start{};
        start.cb = sizeof start;
        start.dwFlags = STARTF_USESTDHANDLES;
        start.hStdOutput = start.hStdError = out;
        auto line = command;  // It may be changed.
        const bool started = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &start, &process);
        CloseHandle(out);
        REQUIRE(started);
    }
    // Closes the window, which has to end the program.
    void close(HWND window) {
        PostMessageW(window, WM_CLOSE, 0, 0);
        REQUIRE(WaitForSingleObject(process.hProcess, 30000) == WAIT_OBJECT_0);
        DWORD code = 1;
        GetExitCodeProcess(process.hProcess, &code);
        CHECK(code == 0);
        forget();
    }
    void forget() {
        CloseHandle(process.hProcess);
        CloseHandle(process.hThread);
        process = {};
    }

    static void write(const fs::path& file, const std::string& text) { std::ofstream(file, std::ios::binary) << text; }

    static std::string read(const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }
    std::string printed() const { return read(folder / "out.txt"); }

    // The program's visible window with this title.
    HWND window(const std::wstring& title) const {
        const HWND found = FindWindowW(L"React2APDevHost", title.c_str());
        DWORD owner = 0;
        if (found) GetWindowThreadProcessId(found, &owner);
        return owner == process.dwProcessId && IsWindowVisible(found) ? found : nullptr;
    }

    fs::path folder = fs::temp_directory_path() / ("react2ap-program-" + std::to_string(GetTickCount64()));
    fs::path resources;
    std::wstring command;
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
    program.start();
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

    program.close(window);
}

TEST_CASE("the app of a plugin keeps its settings on Windows") {
    Program program(leveled().json(), true);
    // The program inherits the variable, so that it leaves the real folder alone.
    std::wstring home(32767, L'\0');
    home.resize(GetEnvironmentVariableW(L"USERPROFILE", home.data(), static_cast<DWORD>(home.size())));
    struct Restore {
        const std::wstring& home;
        ~Restore() { SetEnvironmentVariableW(L"USERPROFILE", home.c_str()); }
    } const restore{home};
    SetEnvironmentVariableW(L"USERPROFILE", (program.folder / "home").c_str());
    const auto memory = program.folder / "home" / "AppData" / "Roaming" / "com.vendor.myfilter";

    const auto open = [&] {
        program.start();
        HWND window = nullptr;
        REQUIRE(waitUntil([&] { return (window = program.window(L"My Filter")) != nullptr; }));
        CHECK(waitUntil([&] { return screenSize(window).cx > 0; }));
        return window;
    };
    program.close(open());
    CHECK(Program::read(memory / "settings.json") == "{\"signal\":\"silence\",\"tempo\":120,\"keyboard\":false}\n");
    CHECK(!Program::read(memory / "state").empty());
    CHECK(program.printed().empty());

    const std::string changed = "{\"signal\":\"sine\",\"tempo\":97.5,\"keyboard\":true}\n";
    Program::write(memory / "settings.json", changed);
    const HWND window = open();
    wchar_t tempo[32]{};
    SendMessageW(GetDlgItem(window, 3), WM_GETTEXT, 32, reinterpret_cast<LPARAM>(tempo));
    CHECK(std::wstring(tempo) == L"97.5");
    program.close(window);
    CHECK(Program::read(memory / "settings.json") == changed);
}
