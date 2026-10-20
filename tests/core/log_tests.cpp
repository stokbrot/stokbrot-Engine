#include "stok/core/log.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

STOK_DEFINE_LOG_CATEGORY(TestA, "test_a")
STOK_DEFINE_LOG_CATEGORY(TestB, "test_b")

namespace {

namespace fs = std::filesystem;

// Silences the console and routes the log into a fresh file for one test case.
struct LogCapture {
    fs::path path;
    explicit LogCapture(const std::string &name)
        : path(fs::temp_directory_path() / "stok_tests" / "log" / (name + ".log")) {
        stok::logSetConsoleEnabled(false);
        stok::logRemoveFileSinks();
        std::string error;
        REQUIRE_MESSAGE(stok::logAddFileSink(path, &error), error);
        stok::logSetCategoryLevel("*", stok::LogLevel::Info, nullptr);
    }
    ~LogCapture() {
        stok::logRemoveFileSinks();
        stok::logSetConsoleEnabled(true);
        stok::logSetCategoryLevel("*", stok::LogLevel::Info, nullptr);
    }
    std::vector<std::string> lines() const {
        stok::logFlush();
        std::ifstream file(path);
        std::vector<std::string> result;
        for (std::string line; std::getline(file, line);) {
            result.push_back(line);
        }
        return result;
    }
};

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("Log: a line has time, level, category and the formatted message") {
    LogCapture capture("format");
    STOK_LOG_INFO(TestA, "hello {} {:.2f} {}", 42, 3.14159, "world");
    const auto lines = capture.lines();
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].front() == '[');
    CHECK(contains(lines[0], "[info] [test_a] hello 42 3.14 world"));
}

TEST_CASE("Log: lines below the category level are dropped") {
    LogCapture capture("levels");
    stok::logSetCategoryLevel("test_a", stok::LogLevel::Warn, nullptr);
    STOK_LOG_TRACE(TestA, "trace");
    STOK_LOG_DEBUG(TestA, "debug");
    STOK_LOG_INFO(TestA, "info");
    STOK_LOG_WARN(TestA, "warn");
    STOK_LOG_ERROR(TestA, "error");
    STOK_LOG_CRITICAL(TestA, "critical");
    const auto lines = capture.lines();
    REQUIRE(lines.size() == 3);
    CHECK(contains(lines[0], "[warn] [test_a] warn"));
    CHECK(contains(lines[1], "[error] [test_a] error"));
    CHECK(contains(lines[2], "[critical] [test_a] critical"));
}

TEST_CASE("Log: disabled levels do not even format the arguments") {
    LogCapture capture("lazy");
    stok::logSetCategoryLevel("test_a", stok::LogLevel::Error, nullptr);
    int evaluated = 0;
    auto expensive = [&] { return ++evaluated; };
    STOK_LOG_INFO(TestA, "value {}", expensive());
    CHECK(evaluated == 0);
    STOK_LOG_ERROR(TestA, "value {}", expensive());
    CHECK(evaluated == 1);
}

TEST_CASE("Log: categories are independent and can be set by name or all at once") {
    LogCapture capture("categories");
    CHECK(stok::logSetCategoryLevel("test_a", stok::LogLevel::Off, nullptr));
    STOK_LOG_CRITICAL(TestA, "silenced");
    STOK_LOG_INFO(TestB, "still on");
    auto lines = capture.lines();
    REQUIRE(lines.size() == 1);
    CHECK(contains(lines[0], "[test_b] still on"));

    CHECK(stok::logSetCategoryLevel("*", stok::LogLevel::Debug, nullptr));
    CHECK(stokLogCategoryTestA.level() == stok::LogLevel::Debug);
    CHECK(stokLogCategoryTestB.level() == stok::LogLevel::Debug);
    CHECK(stokLogCategoryCore.level() == stok::LogLevel::Debug); // the built-in ones too
}

TEST_CASE("Log: an unknown category name is an error that lists the known ones") {
    LogCapture capture("unknown_category");
    std::string error;
    CHECK_FALSE(stok::logSetCategoryLevel("no_such_category", stok::LogLevel::Debug, &error));
    CHECK(contains(error, "no_such_category"));
    CHECK(contains(error, "test_a"));
    CHECK(contains(error, "core"));
}

TEST_CASE("Log: level names parse case-insensitively") {
    stok::LogLevel level = stok::LogLevel::Info;
    CHECK(stok::parseLogLevel("WARN", level));
    CHECK(level == stok::LogLevel::Warn);
    CHECK(stok::parseLogLevel("Critical", level));
    CHECK(level == stok::LogLevel::Critical);
    CHECK(stok::parseLogLevel("off", level));
    CHECK(level == stok::LogLevel::Off);
    CHECK_FALSE(stok::parseLogLevel("verbose", level));
    CHECK_FALSE(stok::parseLogLevel("", level));
    CHECK(std::string(stok::logLevelName(stok::LogLevel::Debug)) == "debug");
}

TEST_CASE("Log: error and critical lines carry file:line") {
    LogCapture capture("fileline");
    STOK_LOG_WARN(TestA, "no location here");
    STOK_LOG_ERROR(TestA, "with location");
    const auto lines = capture.lines();
    REQUIRE(lines.size() == 2);
    CHECK_FALSE(contains(lines[0], "log_tests.cpp"));
    CHECK(contains(lines[1], "with location (log_tests.cpp:"));
}

TEST_CASE("Log: warnings, errors and critical lines are counted") {
    LogCapture capture("counts");
    const auto before = stok::logCounts();
    STOK_LOG_INFO(TestA, "not counted");
    STOK_LOG_WARN(TestA, "w");
    STOK_LOG_WARN(TestA, "w");
    STOK_LOG_ERROR(TestA, "e");
    STOK_LOG_CRITICAL(TestA, "c");
    stok::logSetCategoryLevel("test_a", stok::LogLevel::Off, nullptr);
    STOK_LOG_CRITICAL(TestA, "filtered lines are not counted");
    const auto after = stok::logCounts();
    CHECK(after.warnings - before.warnings == 2);
    CHECK(after.errors - before.errors == 1);
    CHECK(after.critical - before.critical == 1);
}

TEST_CASE("Log: a file sink that cannot be created reports why") {
    const fs::path blocker = fs::temp_directory_path() / "stok_tests" / "log" / "blocker.txt";
    fs::create_directories(blocker.parent_path());
    std::ofstream(blocker) << "x";
    std::string error;
    CHECK_FALSE(stok::logAddFileSink(blocker / "sub" / "x.log", &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(stok::logAddFileSink(blocker / "sub" / "x.log", nullptr)); // error pointer is optional
}

TEST_CASE("Log: removing the file sinks stops writing to the file") {
    LogCapture capture("remove_sinks");
    STOK_LOG_INFO(TestA, "before");
    stok::logRemoveFileSinks();
    STOK_LOG_INFO(TestA, "after");
    const auto lines = capture.lines();
    REQUIRE(lines.size() == 1);
    CHECK(contains(lines[0], "before"));
}

TEST_CASE("Log: lines written from several threads never interleave") {
    LogCapture capture("threads");
    constexpr int THREADS = 8;
    constexpr int LINES_PER_THREAD = 200;
    std::vector<std::thread> threads;
    for (int t = 0; t < THREADS; ++t) {
        threads.emplace_back([t] {
            for (int i = 0; i < LINES_PER_THREAD; ++i) {
                STOK_LOG_INFO(TestA, "thread {} message {} end", t, i);
            }
        });
    }
    for (auto &thread : threads) {
        thread.join();
    }

    const auto lines = capture.lines();
    CHECK(lines.size() == static_cast<size_t>(THREADS * LINES_PER_THREAD));
    std::set<std::string> messages;
    for (const auto &line : lines) {
        const size_t start = line.find("[test_a] ");
        REQUIRE(start != std::string::npos);
        const std::string message = line.substr(start + 9);
        // exactly one "thread", one "message" and the closing "end": no two writes mixed
        CHECK(message.rfind("thread ", 0) == 0);
        CHECK(message.size() > 4);
        CHECK(message.substr(message.size() - 4) == " end");
        messages.insert(message);
    }
    CHECK(messages.size() == static_cast<size_t>(THREADS * LINES_PER_THREAD)); // none lost or doubled
}
