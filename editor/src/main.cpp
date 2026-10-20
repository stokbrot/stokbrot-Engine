#include "stok/core/version.hpp"

#include <cstdio>

int main() {
    std::printf("stok_editor: Stokbrot Engine %s\n", stok::engineVersion());
    return 0;
}
