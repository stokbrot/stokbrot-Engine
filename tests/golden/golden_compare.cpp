// stok_golden_compare: compares a rendered PNG with a golden image (tests/golden/). Used by the golden-image tests and by hand.
//
//   stok_golden_compare ACTUAL.png EXPECTED.png [--tolerance N] [--max-diff-fraction F] [--diff OUT.png]
//
// A pixel differs if any channel is off by more than N (0..255, default 0). The images match if at most the fraction F
// (0..1, default 0) of the pixels differ and the sizes are equal. --diff writes where they differ (red) over a darkened
// copy of the expected image, also when they match. Exit codes: 0 match, 1 mismatch, 2 usage error or unreadable file.
#include "stok/core/image.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace {

constexpr int EXIT_MATCH = 0;
constexpr int EXIT_MISMATCH = 1;
constexpr int EXIT_PROBLEM = 2;

int usage(const char *message) {
    if (message != nullptr) {
        std::fprintf(stderr, "stok_golden_compare: %s\n", message);
    }
    std::fputs("usage: stok_golden_compare ACTUAL.png EXPECTED.png [--tolerance N] [--max-diff-fraction F] [--diff OUT.png]\n", stderr);
    return EXIT_PROBLEM;
}

} // namespace

int main(int argc, char **argv) {
    std::string actualPath;
    std::string expectedPath;
    std::string diffPath;
    stok::ImageCompareOptions options;
    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        auto value = [&](const char *name) -> const char * {
            if (i + 1 >= argc) {
                usage((std::string(name) + " needs a value").c_str());
                return nullptr;
            }
            return argv[++i];
        };
        if (argument == "--tolerance") {
            const char *text = value("--tolerance");
            char *end = nullptr;
            const long tolerance = text != nullptr ? std::strtol(text, &end, 10) : -1;
            if (text == nullptr || *end != '\0' || tolerance < 0 || tolerance > 255) {
                return usage("--tolerance must be an integer between 0 and 255");
            }
            options.channelTolerance = static_cast<int>(tolerance);
        } else if (argument == "--max-diff-fraction") {
            const char *text = value("--max-diff-fraction");
            char *end = nullptr;
            const double fraction = text != nullptr ? std::strtod(text, &end) : -1.0;
            if (text == nullptr || *end != '\0' || !(fraction >= 0.0 && fraction <= 1.0)) {
                return usage("--max-diff-fraction must be a number between 0 and 1");
            }
            options.maxDifferentFraction = fraction;
        } else if (argument == "--diff") {
            const char *text = value("--diff");
            if (text == nullptr) {
                return EXIT_PROBLEM;
            }
            diffPath = text;
        } else if (!argument.empty() && argument[0] == '-') {
            return usage(("unknown option " + std::string(argument)).c_str());
        } else if (positional == 0) {
            actualPath = argument;
            ++positional;
        } else if (positional == 1) {
            expectedPath = argument;
            ++positional;
        } else {
            return usage("too many arguments");
        }
    }
    if (positional != 2) {
        return usage("need an actual and an expected image");
    }

    std::string error;
    const auto actual = stok::readPng(actualPath, &error);
    if (!actual) {
        return usage(error.c_str());
    }
    const auto expected = stok::readPng(expectedPath, &error);
    if (!expected) {
        return usage(error.c_str());
    }

    const stok::ImageCompareResult result = stok::compareImages(*actual, *expected, options);
    if (!result.sameSize) {
        std::printf("MISMATCH: sizes differ, actual %ux%u, expected %ux%u\n", actual->width, actual->height, expected->width,
                    expected->height);
        return EXIT_MISMATCH;
    }
    if (!diffPath.empty() && !stok::writePng(diffPath, stok::makeDiffImage(*actual, *expected, options.channelTolerance), &error)) {
        return usage(error.c_str());
    }
    std::printf("%s: %llu of %llu pixels differ by more than %d (%.4f%%, allowed %.4f%%), max channel difference %d, mean error %.4f\n",
                result.match ? "MATCH" : "MISMATCH", static_cast<unsigned long long>(result.differentPixels),
                static_cast<unsigned long long>(result.pixels), options.channelTolerance,
                100.0 * static_cast<double>(result.differentPixels) / static_cast<double>(result.pixels),
                100.0 * options.maxDifferentFraction, result.maxChannelDifference, result.meanAbsoluteError);
    return result.match ? EXIT_MATCH : EXIT_MISMATCH;
}
