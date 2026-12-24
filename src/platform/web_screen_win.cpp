#include <chrono>
#include <cmath>
#include <utility>

#include "choc/gui/choc_WebView.h"
#include "choc/text/choc_JSON.h"
#include "platform/files.h"
#include "platform/web_screen.h"

// Needs windows.h, which choc includes.
#include <shellapi.h>

namespace react2ap {
namespace {

constexpr UINT frameMilliseconds = 16;
constexpr UINT_PTR frameTimer = 1;
constexpr const wchar_t* runtimeLink = L"https://go.microsoft.com/fwlink/p/?LinkId=2124703";
constexpr const wchar_t* runtimeMessage =
    L"This plugin needs the Microsoft Edge WebView2 Runtime to show its screen.\n\n"
    L"Click here to download it, then open this window again.";

// The page replaces `receive` with its own function. Keys that the page leaves alone go to the host.
constexpr const char* connectScript = R"((() => {
  const post = window.__react2apPost, postKey = window.__react2apKey;
  window.__react2ap = { send(text) { post(text); }, receive() {} };
  const pass = event => {
    const at = event.composedPath()[0];
    const isText = at instanceof Element && (at.isContentEditable || at.matches('input, textarea, select'));
    if (!event.defaultPrevented && !isText && !event.isComposing) postKey(event.keyCode, event.type === 'keydown');
  };
  window.addEventListener('keydown', pass);
  window.addEventListener('keyup', pass);
})();)";

HMODULE thisModule() {
    static const char here = 0;
    HMODULE module = nullptr;
    // Pinned, because the system may still call into the web view's code after it is closed.
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&here), &module);
    return module;
}

bool hasRuntime() {
    auto loader = choc::ui::getWebview2LoaderDLL();
    if (!loader) return false;
    using GetVersion = HRESULT(STDAPICALLTYPE*)(PCWSTR, LPWSTR*);
    const auto getVersion = reinterpret_cast<GetVersion>(loader.findFunction("GetAvailableCoreWebView2BrowserVersionString"));
    LPWSTR version = nullptr;
    const bool found = getVersion && getVersion(nullptr, &version) == S_OK && version;
    CoTaskMemFree(version);
    return found;
}

void openLink(const wchar_t* link) { ShellExecuteW(nullptr, L"open", link, nullptr, nullptr, SW_SHOWNORMAL); }

void makeChild(HWND window, HWND parent) {
    SetWindowLongPtrW(window, GWL_STYLE, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS);
    SetParent(window, parent);
}

// A window of its own around the web view, which keeps the time and shows the message without a web view.
class WindowsWebScreen final : public WebScreen {
public:
    WindowsWebScreen(const std::filesystem::path& folder, const std::optional<std::string>& devServer, ScreenSize size,
                     WebScreenCallbacks newCallbacks)
        : callbacks(std::move(newCallbacks)) {
        window = CreateWindowExW(0, windowClass(), L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, static_cast<int>(size.width),
                                 static_cast<int>(size.height), nullptr, nullptr, thisModule(), nullptr);
        if (!window) return;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        if (hasRuntime()) {
            web = std::make_unique<choc::ui::WebView>(options(folder, devServer));
            if (web->loadedOK()) {
                makeChild(view(), window);
                ShowWindow(view(), SW_SHOW);
            } else {
                web.reset();
            }
        }
        setSize(size);
        startTimer();
    }

    ~WindowsWebScreen() override {
        web.reset();
        if (!window) return;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        DestroyWindow(window);
    }

    bool isLoaded() const { return window != nullptr; }

    bool setParent(void* parent) override {
        if (!parent || !window) return false;
        makeChild(window, static_cast<HWND>(parent));
        ShowWindow(window, SW_SHOW);
        return true;
    }

    void setSize(ScreenSize size) override {
        const auto width = static_cast<int>(size.width), height = static_cast<int>(size.height);
        if (window) SetWindowPos(window, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (window && web) SetWindowPos(view(), nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void setVisible(bool visible) override {
        if (!window) return;
        ShowWindow(window, visible ? SW_SHOW : SW_HIDE);
        if (visible) startTimer();
        else KillTimer(window, frameTimer);
    }

    void send(std::string_view text) override {
        if (web) web->evaluateJavascript("window.__react2ap.receive(" + choc::json::getEscapedQuotedString(text) + ");");
    }

private:
    using Clock = std::chrono::steady_clock;

    choc::ui::WebView::Options options(const std::filesystem::path& folder, const std::optional<std::string>& devServer) {
        using Options = choc::ui::WebView::Options;
        Options o;
        // WebView2 answers only for addresses it knows, so this is a host name that never leaves the computer.
        o.customSchemeURI = "https://react2ap.localhost/";
        o.transparentBackground = true;
        // With a development server there are no files, which also keeps the address above from the network.
        o.fetchResource = [folder, isLocal = !devServer](const std::string& path) -> std::optional<Options::Resource> {
            auto file = isLocal ? readScreenFile(folder, path) : std::nullopt;
            if (!file) return {};
            return Options::Resource(file->content, std::move(file->mimeType));
        };
        // Asked only about addresses outside the plugin, as on macOS.
        const auto origin = devServer ? localOrigin(*devServer) : std::nullopt;
        o.shouldAllowRequest = [origin](const Options::Request& request) {
            if (origin && request.type == Options::Request::Type::navigation && localOrigin(request.uri) == origin) return true;
            if ((request.type == Options::Request::Type::newWindow || request.isMainFrame) && isExternalLink(request.uri))
                openLink(fromUtf8(request.uri).c_str());
            return false;
        };
        // The web view is made in the background. Loads the page again, now with the scripts in it.
        o.webviewIsReady = [this, address = devServer.value_or("")](choc::ui::WebView& ready) {
            connect(ready);
            ready.navigate(address);
        };
        return o;
    }

    void connect(choc::ui::WebView& ready) {
        ready.bind("__react2apPost", [this](const choc::value::ValueView& arguments) {
            if (arguments.isArray() && arguments.size() == 1 && arguments[0].isString()) {
                const std::string text(arguments[0].getString());
                const auto receive = callbacks.receive;  // Survives this object, which the call may delete.
                receive(text);
            }
            return choc::value::Value();
        });
        ready.bind("__react2apKey", [this](const choc::value::ValueView& arguments) {
            if (arguments.isArray() && arguments.size() == 2 && arguments[1].isBool())
                passKey(arguments[0].getWithDefault<int64_t>(0), arguments[1].getBool());
            return choc::value::Value();
        });
        ready.addInitScript(connectScript);
    }

    void passKey(int64_t key, bool isDown) const {
        const HWND parent = window ? GetParent(window) : nullptr;
        if (!parent || key <= 0 || key > 254) return;
        const LPARAM scan = static_cast<LPARAM>(MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC)) << 16;
        PostMessageW(parent, isDown ? WM_KEYDOWN : WM_KEYUP, static_cast<WPARAM>(key), scan | (isDown ? 1 : 0xC0000001));
    }

    HWND view() const { return static_cast<HWND>(web->getViewHandle()); }

    void startTimer() {
        last = Clock::now();
        SetTimer(window, frameTimer, frameMilliseconds, nullptr);
    }

    void paintMessage() const {
        PAINTSTRUCT paint;
        const HDC context = BeginPaint(window, &paint);
        RECT area;
        GetClientRect(window, &area);
        FillRect(context, &area, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        InflateRect(&area, -area.right / 10, -area.bottom / 4);
        SelectObject(context, GetStockObject(DEFAULT_GUI_FONT));
        SetBkMode(context, TRANSPARENT);
        DrawTextW(context, runtimeMessage, -1, &area, DT_CENTER | DT_WORDBREAK);
        EndPaint(window, &paint);
    }

    static const wchar_t* windowClass() {
        static const ATOM atom = [] {
            WNDCLASSW type{};
            type.lpfnWndProc = handle;
            type.hInstance = thisModule();
            type.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
            type.lpszClassName = L"React2APScreen";
            return RegisterClassW(&type);
        }();
        return reinterpret_cast<const wchar_t*>(static_cast<uintptr_t>(atom));
    }

    static LRESULT CALLBACK handle(HWND window, UINT message, WPARAM w, LPARAM l) {
        auto* me = reinterpret_cast<WindowsWebScreen*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!me) return DefWindowProcW(window, message, w, l);
        switch (message) {
            case WM_TIMER: {
                const auto now = Clock::now();
                const double seconds = std::chrono::duration<double>(now - std::exchange(me->last, now)).count();
                const auto update = me->callbacks.update;  // May delete the screen.
                update(seconds);
                return 0;
            }
            case WM_SETFOCUS:
                if (me->web) SetFocus(me->view());
                return 0;
            case WM_PAINT:
                if (me->web) break;
                me->paintMessage();
                return 0;
            case WM_LBUTTONUP:
                if (!me->web) openLink(runtimeLink);
                return 0;
            case WM_NCDESTROY:  // The host may destroy its window first.
                me->window = nullptr;
                break;
            default: break;
        }
        return DefWindowProcW(window, message, w, l);
    }

    WebScreenCallbacks callbacks;
    HWND window = nullptr;
    Clock::time_point last;
    std::unique_ptr<choc::ui::WebView> web;  // Null without the runtime.
};

}  // namespace

std::unique_ptr<WebScreen> WebScreen::create(const std::filesystem::path& folder, const std::optional<std::string>& devServer,
                                             ScreenSize size, WebScreenCallbacks callbacks) {
    auto screen = std::make_unique<WindowsWebScreen>(folder, devServer, size, std::move(callbacks));
    if (!screen->isLoaded()) return nullptr;
    return screen;
}

double WebScreen::systemScale() { return GetDpiForSystem() / 96.0; }

}  // namespace react2ap
