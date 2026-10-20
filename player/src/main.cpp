#include "stok/core/version.hpp"

#include <cstdio>

int main() {
    std::printf("stok_player: Stokbrot Engine %s\n", stok::engineVersion());
    return 0;
}
