// Writes the block catalog to the given path. Used by the update-contracts target.
#include <fstream>
#include <iostream>

#include "engine/catalog.h"

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: react2ap_write_catalog <output.json>\n";
        return 2;
    }

    std::ofstream file(argv[1], std::ios::binary);
    file << react2ap::catalogToJson();
    file.close();

    if (!file) {
        std::cerr << "cannot write " << argv[1] << "\n";
        return 1;
    }
    return 0;
}
