// Tiny program that fails an assertion on purpose, so tests/assert_smoke.py can check what a real
// failure looks like: logged with file(line), then the process terminates.
//   stok_assert_demo assert|verify [log file]

#include "stok/core/assert.hpp"
#include "stok/core/crash.hpp"
#include "stok/core/log.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

int main(int argc, char **argv) {
    if (argc < 2 || (std::strcmp(argv[1], "assert") != 0 && std::strcmp(argv[1], "verify") != 0)) {
        std::fprintf(stderr, "usage: stok_assert_demo assert|verify [log file]\n");
        return 2;
    }
    stok::installCrashHandler({.directory = std::filesystem::temp_directory_path() / "stok_tests" / "assert_demo_crashes", .programName = "stok_assert_demo", .showMessageBox = false});
    if (argc > 2) {
        std::string error;
        if (!stok::logAddFileSink(argv[2], &error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 2;
        }
    }

    if (std::strcmp(argv[1], "verify") == 0) {
        STOK_VERIFY(1 + 1 == 3, "math is broken: {}", 42);
    } else {
        STOK_ASSERT(1 + 1 == 3, "math is broken: {}", 42);
    }

    // only reached when the assertion is compiled out (release builds)
    std::puts("assertion compiled out");
    return 0;
}
