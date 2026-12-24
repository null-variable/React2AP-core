// The plugin as a program. Its files are in the folder Resources next to it.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string>

#include "apps/devhost/window.h"

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    std::wstring program(MAX_PATH, L'\0');
    DWORD length = 0;
    while ((length = GetModuleFileNameW(nullptr, program.data(), static_cast<DWORD>(program.size()))) == program.size())
        program.resize(program.size() * 2);
    program.resize(length);
    return react2ap::runWindow({std::filesystem::path(program).parent_path() / "Resources", true});
}
