// The dialog blocks the thread that shows it, so it has one of its own.
#include <windows.h>

#include <shobjidl.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <utility>

#include "platform/file_dialog.h"
#include "platform/files.h"

namespace react2ap {
namespace {

constexpr UINT finishedMessage = WM_APP + 1;
constexpr UINT closeCheckMilliseconds = 30;

struct Shared {
    std::atomic<bool> closing{false};
    std::mutex mutex;
    std::optional<std::filesystem::path> file;
};

// The dialog's own thread asks for this again and again, because a dialog can only be closed from there
// and only once it is open.
thread_local IFileOpenDialog* openDialog = nullptr;
thread_local Shared* openShared = nullptr;

void CALLBACK closeWhenAsked(HWND, UINT, UINT_PTR, DWORD) {
    if (!openDialog || !openShared->closing) return;
    // Its method Close() reports success from here, but leaves the dialog open. So this presses Cancel.
    IOleWindow* shown = nullptr;
    HWND window = nullptr;
    if (FAILED(openDialog->QueryInterface(IID_PPV_ARGS(&shown)))) return;
    if (SUCCEEDED(shown->GetWindow(&window)) && window) PostMessageW(window, WM_COMMAND, IDCANCEL, 0);
    shown->Release();
}

std::optional<std::filesystem::path> ask(const std::wstring& pattern, HWND owner, Shared& shared) {
    std::optional<std::filesystem::path> file;
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return file;
    const COMDLG_FILTERSPEC filter{L"Audio", pattern.c_str()};
    dialog->SetFileTypes(1, &filter);
    dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR);
    openDialog = dialog;
    openShared = &shared;
    const auto timer = SetTimer(nullptr, 0, closeCheckMilliseconds, closeWhenAsked);
    if (!shared.closing && dialog->Show(owner) == S_OK) {
        IShellItem* item = nullptr;
        PWSTR path = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) file = path;
        CoTaskMemFree(path);
        if (item) item->Release();
    }
    KillTimer(nullptr, timer);
    openDialog = nullptr;
    openShared = nullptr;
    dialog->Release();
    return file;
}

class WindowsFileDialog final : public FileDialog {
public:
    WindowsFileDialog(const std::vector<std::string>& extensions, Done newDone) : done(std::move(newDone)) {
        HMODULE module = nullptr;
        // Pinned, because the thread may end after the plugin is gone.
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&handle), &module);
        static const ATOM atom = [&] {
            WNDCLASSW type{};
            type.lpfnWndProc = handle;
            type.hInstance = module;
            type.lpszClassName = L"React2APFileDialog";
            return RegisterClassW(&type);
        }();
        window = CreateWindowExW(0, reinterpret_cast<LPCWSTR>(static_cast<uintptr_t>(atom)), L"", 0, 0, 0, 0, 0,
                                 HWND_MESSAGE, nullptr, module, nullptr);
        if (!window) return;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        std::wstring pattern;
        for (const auto& extension : extensions) pattern += (pattern.empty() ? L"*." : L";*.") + fromUtf8(extension).wstring();
        const HWND active = GetActiveWindow();
        std::thread([shared = shared, pattern, target = window, owner = active ? GetAncestor(active, GA_ROOT) : nullptr] {
            const bool ready = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
            auto file = ready ? ask(pattern, owner, *shared) : std::nullopt;
            if (ready) CoUninitialize();
            {
                const std::lock_guard lock(shared->mutex);
                shared->file = std::move(file);
            }
            if (!shared->closing) PostMessageW(target, finishedMessage, 0, 0);
        }).detach();
    }

    ~WindowsFileDialog() override {
        shared->closing = true;
        if (!window) return;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        DestroyWindow(window);
    }

    bool isOpen() const { return window != nullptr; }

private:
    static LRESULT CALLBACK handle(HWND window, UINT message, WPARAM w, LPARAM l) {
        auto* me = reinterpret_cast<WindowsFileDialog*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!me || message != finishedMessage) return DefWindowProcW(window, message, w, l);
        std::optional<std::filesystem::path> file;
        {
            const std::lock_guard lock(me->shared->mutex);
            file = std::move(me->shared->file);
        }
        if (const auto finished = std::exchange(me->done, {})) finished(std::move(file));  // May delete the dialog.
        return 0;
    }

    Done done;  // Empty after the call.
    const std::shared_ptr<Shared> shared = std::make_shared<Shared>();
    HWND window = nullptr;  // Brings the answer to the main thread.
};

}  // namespace

std::unique_ptr<FileDialog> openFileDialog(const std::vector<std::string>& extensions, FileDialog::Done done) {
    auto dialog = std::make_unique<WindowsFileDialog>(extensions, std::move(done));
    if (!dialog->isOpen()) return nullptr;
    return dialog;
}

}  // namespace react2ap
