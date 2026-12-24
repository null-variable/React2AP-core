// Does the same as window_mac.mm.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <commctrl.h>
#include <objbase.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>

#include "app_memory.h"
#include "audio.h"
#include "engine/json.h"
#include "folder_watch.h"
#include "host.h"
#include "piano.h"
#include "platform/file_dialog.h"
#include "platform/files.h"
#include "window.h"

// The current look of the controls.
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using namespace react2ap;
namespace fs = std::filesystem;

namespace {

// In pixels of a display without scaling. scaled() makes them those of the window.
constexpr int barHeight = 40, smallestWidth = 560;
constexpr UINT_PTR frameTimer = 1, pollTimer = 2;
constexpr UINT frameMilliseconds = 16, pollMilliseconds = 100;
constexpr DWORD windowStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
constexpr int signalId = 1, playId = 2, tempoId = 3, keyboardId = 4;

// Scan codes, which stand for places on the keyboard.
constexpr Piano::Codes pianoKeys{0x1E, 0x11, 0x1F, 0x12, 0x20, 0x21, 0x14, 0x22, 0x15, 0x23,
                                 0x16, 0x24, 0x25, 0x18, 0x26, 0x19, 0x27, 0x2C, 0x2D};

std::wstring wide(const std::string& text) { return fromUtf8(text).wstring(); }

class DevWindow {
public:
    explicit DevWindow(const WindowOptions& options)
        : folder(options.resources),
          isApp(options.isApp),
          host(std::make_unique<DevHost>([this](ScreenSize size) {
              fitTo(size);
              return true;
          }, options.isApp ? "standalone" : "devhost")),
          audio(std::make_unique<AudioDevice>(*host)),
          piano(pianoKeys, [this](const MidiBytes& message) { audio->play(message); }) {
        if (!isApp) watch.emplace(folder);
        makeWindow();
        load();
        if (isApp) recall();
        openAudio();
        center();
        ShowWindow(window, SW_SHOWNORMAL);
        SetForegroundWindow(window);
        SetFocus(window);
        SetTimer(window, frameTimer, frameMilliseconds, nullptr);
        SetTimer(window, pollTimer, pollMilliseconds, nullptr);
    }

    ~DevWindow() {
        remember();
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        dialog.reset();
        audio.reset();
        host.reset();  // Closes the plugin's screen while its parent is still there.
        DestroyWindow(window);
        DeleteObject(font);
    }

    DevWindow(const DevWindow&) = delete;
    DevWindow& operator=(const DevWindow&) = delete;

    // Sees each message before the control it is for. True when that must not get it.
    bool takes(const MSG& message) {
        const int code = static_cast<int>((message.lParam >> 16) & 0xFF);
        if (message.message == WM_KEYUP || message.message == WM_SYSKEYUP) return piano.release(code);
        if (message.message != WM_KEYDOWN) return false;
        if (message.hwnd == tempo) {
            if (message.wParam != VK_RETURN) return false;
            SetFocus(window);  // Ends the editing.
            return true;
        }
        if (GetAncestor(message.hwnd, GA_ROOT) != window || !IsWindowEnabled(keyboard) || !isChecked(keyboard) ||
            GetKeyState(VK_CONTROL) < 0)
            return false;
        return piano.press(code);
    }

private:
    int scaled(int length) const { return MulDiv(length, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI); }
    double scale() const { return static_cast<double>(dpi) / USER_DEFAULT_SCREEN_DPI; }
    static bool isChecked(HWND button) { return SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED; }

    // ---- Plugin

    void poll() {
        if (audio->hasChanged()) openAudio();
        if (watch && watch->hasChanged()) load();
    }

    void load() {
        isLoading = true;  // Making a web view handles messages, also those of the timers.
        const auto errors = host->load(folder);
        if (errors.empty()) {
            // The window of the plugin before went with it.
            gui = nullptr;
            loadProblem.clear();
            piano.releaseAll();
            SetWindowTextW(window, wide(host->info().name).c_str());
            EnableWindow(keyboard, host->takesMidi());
            openScreen();
            if (!isApp) std::cout << R"({"loaded":)" << jsonString(host->info().id) << "}" << std::endl;
        } else {
            loadProblem = errors.front().message;
            if (!isApp) std::cout << errorsToJson(errors) << std::endl;
        }
        isLoading = false;
        showStatus();
    }

    // Before the audio starts.
    void recall() {
        if (!host->plugin()) return;
        const AppMemory memory(appDataFolder(host->info()));
        if (const auto state = memory.state(); state && !host->setState(*state))
            loadProblem = "The settings of the last time cannot be read";
        const auto settings = memory.settings();
        host->setSignal(settings.signal);
        lastSignal = settings.signal;
        showSignal();
        showTempo(settings.tempo);
        SendMessageW(keyboard, BM_SETCHECK, settings.keyboard ? BST_CHECKED : BST_UNCHECKED, 0);
    }

    void remember() const {
        if (!isApp || !host->plugin()) return;
        const AppSettings settings{lastSignal, changeTempo(), isChecked(keyboard)};
        AppMemory(appDataFolder(host->info())).save(settings, host->state());
    }

    void openScreen() {
        const auto* plugin = host->plugin();
        const auto* found = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
        ScreenSize size{static_cast<uint32_t>(scaled(smallestWidth)), 0};
        bool isResizable = false;
        if (found && found->create(plugin, CLAP_WINDOW_API_WIN32, false)) {
            gui = found;
            // Keeps the size the user has chosen, unless the plugin asks for another one now.
            ScreenSize wanted;
            gui->set_scale(plugin, 1);
            gui->get_size(plugin, &wanted.width, &wanted.height);
            const bool isSame = wanted == declared;
            declared = wanted;
            gui->set_scale(plugin, scale());
            gui->get_size(plugin, &size.width, &size.height);
            isResizable = gui->can_resize(plugin);
            if (isResizable && isSame) {
                size = shown;
                gui->adjust_size(plugin, &size.width, &size.height);
                gui->set_size(plugin, size.width, size.height);
            }
            clap_window_t parent{};
            parent.api = CLAP_WINDOW_API_WIN32;
            parent.win32 = area;
            gui->set_parent(plugin, &parent);
            gui->show(plugin);
        } else {
            declared = {};
        }
        const DWORD visible = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)) & (WS_VISIBLE | WS_MINIMIZE);
        SetWindowLongPtrW(window, GWL_STYLE, static_cast<LONG_PTR>(windowStyle | visible | (isResizable ? WS_THICKFRAME : 0)));
        fitTo(size);
    }

    // ---- Window

    // How much larger the window is than the plugin's screen.
    SIZE border() const {
        RECT frame{};
        AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)), FALSE, 0, dpi);
        return {frame.right - frame.left, frame.bottom - frame.top + scaled(barHeight)};
    }

    void fitTo(ScreenSize size) {
        shown = size;
        const SIZE extra = border();
        isFitting = true;
        SetWindowPos(window, nullptr, 0, 0, std::max(static_cast<int>(size.width), scaled(smallestWidth)) + extra.cx,
                     static_cast<int>(size.height) + extra.cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        isFitting = false;
        arrange();
    }

    void arrange() const {
        RECT content{};
        GetClientRect(window, &content);
        const int width = static_cast<int>(shown.width), height = static_cast<int>(shown.height);
        MoveWindow(area, (content.right - width) / 2, scaled(barHeight), width, height, TRUE);
        const auto place = [&](HWND control, int x, int controlWidth, int controlHeight) {
            MoveWindow(control, scaled(x), scaled((barHeight - controlHeight) / 2), scaled(controlWidth), scaled(controlHeight), TRUE);
        };
        place(signal, 10, 130, 24);
        place(play, 148, 60, 24);
        place(tempo, 216, 48, 22);
        place(unit, 268, 32, 16);
        place(keyboard, 304, 84, 20);
        constexpr int statusX = 396, margin = 10;
        place(status, statusX, std::max(0, MulDiv(content.right, USER_DEFAULT_SCREEN_DPI, static_cast<int>(dpi)) - statusX - margin), 16);
    }

    void center() const {
        MONITORINFO monitor{};
        monitor.cbSize = sizeof monitor;
        RECT frame{};
        if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) || !GetWindowRect(window, &frame)) return;
        const RECT& work = monitor.rcWork;
        const LONG x = (work.left + work.right - (frame.right - frame.left)) / 2;
        const LONG y = (work.top + work.bottom - (frame.bottom - frame.top)) / 2;
        SetWindowPos(window, nullptr, std::max(x, work.left), std::max(y, work.top), 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    // While the user drags an edge or a corner. The opposite one stays where it is.
    void adjust(RECT& frame, WPARAM edge) const {
        const SIZE extra = border();
        auto width = static_cast<uint32_t>(std::max<LONG>(frame.right - frame.left - extra.cx, 1));
        auto height = static_cast<uint32_t>(std::max<LONG>(frame.bottom - frame.top - extra.cy, 1));
        gui->adjust_size(host->plugin(), &width, &height);
        const LONG newWidth = std::max(static_cast<int>(width), scaled(smallestWidth)) + extra.cx;
        const LONG newHeight = static_cast<LONG>(height) + extra.cy;
        if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT) frame.left = frame.right - newWidth;
        else frame.right = frame.left + newWidth;
        if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) frame.top = frame.bottom - newHeight;
        else frame.bottom = frame.top + newHeight;
    }

    void takeSize() {
        if (gui) {
            RECT content{};
            GetClientRect(window, &content);
            ScreenSize size{static_cast<uint32_t>(std::max<LONG>(content.right, 1)),
                            static_cast<uint32_t>(std::max<LONG>(content.bottom - scaled(barHeight), 1))};
            gui->adjust_size(host->plugin(), &size.width, &size.height);
            gui->set_size(host->plugin(), size.width, size.height);
            shown = size;
        }
        arrange();
    }

    // The window has come to a display with another scale.
    void rescale(UINT newDpi, const RECT& suggested) {
        dpi = newDpi;
        useFont();
        SetWindowPos(window, nullptr, suggested.left, suggested.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        ScreenSize size{static_cast<uint32_t>(scaled(smallestWidth)), 0};
        if (gui) {
            gui->set_scale(host->plugin(), scale());
            gui->get_size(host->plugin(), &size.width, &size.height);
        }
        fitTo(size);
    }

    void makeWindow() {
        const HINSTANCE module = GetModuleHandleW(nullptr);
        const INITCOMMONCONTROLSEX controls{sizeof controls, ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
        InitCommonControlsEx(&controls);
        WNDCLASSW type{};
        type.lpfnWndProc = handle;
        type.hInstance = module;
        type.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        type.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        type.lpszClassName = L"React2APDevHost";
        RegisterClassW(&type);
        window = CreateWindowExW(0, type.lpszClassName, L"React2AP", windowStyle, CW_USEDEFAULT, CW_USEDEFAULT, 0, 0, nullptr,
                                 nullptr, module, nullptr);
        dpi = GetDpiForWindow(window);

        const auto add = [&](const wchar_t* kind, const wchar_t* text, DWORD style, int id = 0, DWORD extended = 0) {
            return CreateWindowExW(extended, kind, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), module, nullptr);
        };
        area = add(L"STATIC", L"", WS_CLIPCHILDREN);
        signal = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, signalId);
        // In the order of Signal.
        for (const auto* name : {L"Silence", L"Sine 440 Hz", L"Noise", L"Audio file\u2026", L"Audio input"})
            SendMessageW(signal, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
        SendMessageW(signal, CB_SETCURSEL, 0, 0);
        play = add(L"BUTTON", L"Play", BS_AUTOCHECKBOX | BS_PUSHLIKE, playId);
        tempo = add(L"EDIT", L"120", ES_AUTOHSCROLL, tempoId, WS_EX_CLIENTEDGE);
        unit = add(L"STATIC", L"BPM", 0);
        keyboard = add(L"BUTTON", L"Keyboard", BS_AUTOCHECKBOX | WS_DISABLED, keyboardId);
        status = add(L"STATIC", L"", SS_ENDELLIPSIS | SS_NOPREFIX | SS_NOTIFY);  // Shows its tip only with SS_NOTIFY.
        tips = CreateWindowExW(0, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, window, nullptr,
                               module, nullptr);
        SendMessageW(tips, TTM_SETMAXTIPWIDTH, 0, scaled(smallestWidth));
        setTip(TTM_ADDTOOLW, keyboard, L"Play notes with the keys A to ; and change the octave with Z and X");
        setTip(TTM_ADDTOOLW, status, L"");
        useFont();
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));  // It gets messages from here on.
        fitTo({static_cast<uint32_t>(scaled(smallestWidth)), 0});
    }

    void setTip(UINT message, HWND control, const wchar_t* text) const {
        TOOLINFOW tip{};
        tip.cbSize = sizeof tip;
        tip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tip.hwnd = window;
        tip.uId = reinterpret_cast<UINT_PTR>(control);
        tip.lpszText = const_cast<wchar_t*>(text);  // It is only read.
        SendMessageW(tips, message, 0, reinterpret_cast<LPARAM>(&tip));
    }

    void useFont() {
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof metrics;
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, dpi);
        const HFONT next = CreateFontIndirectW(&metrics.lfMessageFont);
        for (const HWND control : {signal, play, tempo, unit, keyboard, status})
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
        if (font) DeleteObject(font);
        font = next;
    }

    void showStatus() const { showProblem(loadProblem.empty() ? audioProblem : loadProblem); }
    void showProblem(const std::string& problem) const {
        const auto text = wide(problem);
        SetWindowTextW(status, text.c_str());
        setTip(TTM_UPDATETIPTEXTW, status, text.c_str());
    }

    // ---- Controls

    void openAudio() {
        audioProblem = audio->open(lastSignal == Signal::device);
        showStatus();
    }

    void showSignal() const { SendMessageW(signal, CB_SETCURSEL, static_cast<WPARAM>(lastSignal), 0); }

    void chooseSignal() {
        const auto chosen = static_cast<Signal>(SendMessageW(signal, CB_GETCURSEL, 0, 0));
        if (chosen == Signal::file) {
            showSignal();  // Stays with the one before until there is a file.
            dialog = openFileDialog({"wav", "aif", "aiff", "flac"}, [this](auto file) {
                std::string problem;
                if (!file) return;
                if (host->setFile(*file, problem)) useSignal(Signal::file);
                else showProblem(problem);
            });
            return;
        }
        host->setSignal(chosen);
        useSignal(chosen);
    }

    void useSignal(Signal next) {
        const bool hadInput = lastSignal == Signal::device;
        lastSignal = next;
        showSignal();
        if (hadInput != (next == Signal::device)) openAudio();
        showStatus();
    }

    void togglePlay() const {
        const bool on = isChecked(play);
        SetWindowTextW(play, on ? L"Stop" : L"Play");
        host->setPlaying(on);
    }

    // Takes what is in the field, which may still be being edited.
    double changeTempo() const {
        wchar_t text[32]{};
        GetWindowTextW(tempo, text, 32);
        const double wanted = std::wcstod(text, nullptr);
        const double value = wanted > 0 ? std::clamp(wanted, 20.0, 999.0) : 120;
        showTempo(value);
        return value;
    }

    void showTempo(double value) const {
        wchar_t text[32]{};
        std::swprintf(text, 32, L"%g", value);
        SetWindowTextW(tempo, text);
        host->setTempo(value);
    }

    void command(int id, int event) {
        if (id == signalId && event == CBN_SELCHANGE) chooseSignal();
        if (id == playId && event == BN_CLICKED) togglePlay();
        if (id == tempoId && event == EN_KILLFOCUS) changeTempo();
        if (id == keyboardId && event == BN_CLICKED) {
            piano.releaseAll();
            SetFocus(window);
        }
    }

    static LRESULT CALLBACK handle(HWND window, UINT message, WPARAM w, LPARAM l) {
        auto* me = reinterpret_cast<DevWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!me) return DefWindowProcW(window, message, w, l);
        switch (message) {
            case WM_TIMER:
                if (me->isLoading) return 0;
                if (w == frameTimer) me->host->update();
                else me->poll();
                return 0;
            case WM_COMMAND: me->command(LOWORD(w), HIWORD(w)); return 0;
            case WM_SIZING:
                if (!me->gui) break;
                me->adjust(*reinterpret_cast<RECT*>(l), w);
                return TRUE;
            case WM_SIZE:
                if (!me->isFitting && w != SIZE_MINIMIZED) me->takeSize();
                return 0;
            case WM_DPICHANGED: me->rescale(LOWORD(w), *reinterpret_cast<const RECT*>(l)); return 0;
            case WM_ACTIVATE:
                if (LOWORD(w) == WA_INACTIVE) me->piano.releaseAll();
                break;
            case WM_LBUTTONDOWN: SetFocus(window); return 0;
            case WM_CTLCOLORSTATIC:
                if (reinterpret_cast<HWND>(l) != me->status) break;
                SetTextColor(reinterpret_cast<HDC>(w), RGB(196, 43, 28));
                SetBkMode(reinterpret_cast<HDC>(w), TRANSPARENT);
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
            case WM_ENDSESSION:  // The program ends without getting to the destructor.
                if (w) me->remember();
                return 0;
            case WM_CLOSE: PostQuitMessage(0); return 0;  // The destructor closes everything in order.
            default: break;
        }
        return DefWindowProcW(window, message, w, l);
    }

    const fs::path folder;
    const bool isApp;
    std::optional<FolderWatch> watch;
    std::unique_ptr<DevHost> host;
    std::unique_ptr<AudioDevice> audio;
    Piano piano;
    std::unique_ptr<FileDialog> dialog;
    const clap_plugin_gui_t* gui = nullptr;  // Null while no screen is shown.
    ScreenSize declared, shown;  // `declared` is without the scale, `shown` in pixels of the window.
    bool isFitting = false, isLoading = false;
    std::string audioProblem, loadProblem;
    Signal lastSignal = Signal::silence;

    UINT dpi = USER_DEFAULT_SCREEN_DPI;
    HFONT font = nullptr;
    HWND window = nullptr;
    HWND area = nullptr;  // Holds the plugin's screen.
    HWND signal = nullptr, play = nullptr, tempo = nullptr, unit = nullptr, keyboard = nullptr, status = nullptr, tips = nullptr;
};

}  // namespace

int react2ap::runWindow(const WindowOptions& options) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
    {
        DevWindow window(options);
        MSG message;
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (window.takes(message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    CoUninitialize();
    return 0;
}
