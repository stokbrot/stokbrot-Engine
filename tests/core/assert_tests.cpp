#include "stok/core/assert.hpp"
#include "stok/core/log.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

std::vector<stok::AssertFailure> g_failures;

void recordFailure(const stok::AssertFailure &failure) { g_failures.push_back(failure); }

// Installs the recording handler and a log file for one test case.
struct AssertCapture {
    fs::path logPath;
    stok::AssertHandler previous;
    explicit AssertCapture(const std::string &name)
        : logPath(fs::temp_directory_path() / "stok_tests" / "assert" / (name + ".log")) {
        g_failures.clear();
        stok::logSetConsoleEnabled(false);
        stok::logRemoveFileSinks();
        std::string error;
        REQUIRE_MESSAGE(stok::logAddFileSink(logPath, &error), error);
        previous = stok::setAssertHandler(recordFailure);
    }
    ~AssertCapture() {
        stok::setAssertHandler(previous);
        stok::logRemoveFileSinks();
        stok::logSetConsoleEnabled(true);
    }
    std::string logText() const {
        stok::logFlush();
        std::ifstream file(logPath);
        std::stringstream text;
        text << file.rdbuf();
        return text.str();
    }
};

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("Assert: a failed VERIFY reports expression, file, line and message") {
    AssertCapture capture("verify_fields");
    const int expectedLine = __LINE__ + 1;
    STOK_VERIFY(1 + 1 == 3, "arithmetic broke: {} != {}", 2, 3);

    REQUIRE(g_failures.size() == 1);
    const auto &failure = g_failures[0];
    CHECK(std::string(failure.expression) == "1 + 1 == 3");
    CHECK(failure.line == expectedLine);
    CHECK(contains(failure.file, "assert_tests.cpp"));
    CHECK(failure.message == "arithmetic broke: 2 != 3");
    CHECK(failure.isVerify);
}

TEST_CASE("Assert: a failure is logged at critical level with file(line) and flushed") {
    AssertCapture capture("verify_logged");
    const int expectedLine = __LINE__ + 1;
    STOK_VERIFY(false, "disk {} is full", "C");

    const std::string log = capture.logText(); // logText() flushes; the line must already be there
    CHECK(contains(log, "[critical] [assert] VERIFY failed: "));
    CHECK(contains(log, "assert_tests.cpp(" + std::to_string(expectedLine) + "): (false) disk C is full"));
}

TEST_CASE("Assert: a passing VERIFY reports nothing and evaluates its condition once") {
    AssertCapture capture("verify_pass");
    int evaluated = 0;
    STOK_VERIFY(++evaluated == 1, "unused");
    CHECK(evaluated == 1);
    CHECK(g_failures.empty());
}

TEST_CASE("Assert: a failing VERIFY evaluates its condition once, too") {
    AssertCapture capture("verify_fail_once");
    int evaluated = 0;
    STOK_VERIFY(++evaluated == 99, "unused");
    CHECK(evaluated == 1);
    CHECK(g_failures.size() == 1);
}

TEST_CASE("Assert: STOK_ASSERT is active exactly when STOK_ASSERTS_ENABLED says so") {
    AssertCapture capture("assert_enabled");
    int evaluated = 0;
    STOK_ASSERT(++evaluated == 99, "this fails in debug and dev builds");
#if STOK_ASSERTS_ENABLED
    CHECK(evaluated == 1);
    REQUIRE(g_failures.size() == 1);
    CHECK_FALSE(g_failures[0].isVerify);
    CHECK(contains(capture.logText(), "ASSERT failed: "));
#else
    // release builds compile the condition out: it is not evaluated and nothing is reported
    CHECK(evaluated == 0);
    CHECK(g_failures.empty());
#endif
}

TEST_CASE("Assert: a passing STOK_ASSERT reports nothing") {
    AssertCapture capture("assert_pass");
    STOK_ASSERT(true, "never reported");
    CHECK(g_failures.empty());
}

TEST_CASE("Assert: setAssertHandler returns the previous handler") {
    const stok::AssertHandler original = stok::setAssertHandler(recordFailure);
    CHECK(stok::setAssertHandler(nullptr) == recordFailure);
    CHECK(stok::setAssertHandler(original) == nullptr);
}
