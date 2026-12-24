// The plugin as a program. Its files are in the folder Resources next to it.
#include <filesystem>
#include <iostream>
#include <system_error>

#include "apps/devhost/window.h"

int main() {
    std::error_code error;
    const auto program = std::filesystem::read_symlink("/proc/self/exe", error);
    if (error) {
        std::cerr << "Cannot find the folder of the program: " << error.message() << "\n";
        return 1;
    }
    return react2ap::runWindow({program.parent_path() / "Resources", true});
}
