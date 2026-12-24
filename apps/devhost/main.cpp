// react2ap_devhost <plugin.clap>: runs the plugin in a window and loads it again whenever its files change.
// The plugin runs on the engine in this program, so only the bundle's resources count.
#include <filesystem>
#include <iostream>

#include "window.h"

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    if (argc != 2) {
        std::cerr << "usage: react2ap_devhost <plugin.clap>\n";
        return 2;
    }
    return react2ap::runWindow({std::filesystem::absolute(argv[1]) / "Contents" / "Resources"});
}
