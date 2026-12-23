// Writes the generated contract files to the given folder. Used by the update-contracts target.
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "bridge/versions.h"
#include "engine/catalog.h"

namespace {

bool write(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary);
    file << text;
    file.close();
    if (!file) std::cerr << "cannot write " << path.string() << "\n";
    return static_cast<bool>(file);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: react2ap_write_contracts <folder>\n";
        return 2;
    }

    const std::filesystem::path folder(argv[1]);
    const bool ok = write(folder / "blocks.json", react2ap::catalogToJson()) &&
                    write(folder / "versions.json", react2ap::versionsToJson());
    return ok ? 0 : 1;
}
