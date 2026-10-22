// The Console panel's filters (Task 6.8): log lines by level, category and text, cvars by name or description. No window.
#include "console_filter.hpp"

#include "stok/core/log.hpp"

#include <doctest/doctest.h>

#include <algorithm>

namespace {

STOK_DEFINE_LOG_CATEGORY(ConsoleTest, "consoletest_history")

using namespace stok;
using namespace stok::editor;

std::vector<LogEntry> sampleLog() {
    return {{1, LogLevel::Info, "render", "pipeline created", 0.1},
            {2, LogLevel::Warn, "asset", "texture missing: Crate.png", 0.2},
            {3, LogLevel::Error, "render", "device lost", 0.3},
            {4, LogLevel::Debug, "editor", "picked entity", 0.4}};
}

} // namespace

TEST_CASE("Console filter: log lines by level") {
    const auto entries = sampleLog();
    CHECK(filterLog(entries, LogLevel::Trace, "", "").size() == 4);
    CHECK(filterLog(entries, LogLevel::Info, "", "") == std::vector<size_t>{0, 1, 2});
    CHECK(filterLog(entries, LogLevel::Error, "", "") == std::vector<size_t>{2});
    CHECK(filterLog(entries, LogLevel::Critical, "", "").empty());
}

TEST_CASE("Console filter: log lines by category and text, ignoring case") {
    const auto entries = sampleLog();
    CHECK(filterLog(entries, LogLevel::Trace, "render", "") == std::vector<size_t>{0, 2});
    CHECK(filterLog(entries, LogLevel::Trace, "", "CRATE") == std::vector<size_t>{1});
    CHECK(filterLog(entries, LogLevel::Trace, "", "editor") == std::vector<size_t>{3}); // the text also matches the category
    CHECK(filterLog(entries, LogLevel::Warn, "render", "lost") == std::vector<size_t>{2});
    CHECK(filterLog(entries, LogLevel::Trace, "nope", "").empty());
}

TEST_CASE("Console filter: cvars by name or description") {
    std::vector<CVarInfo> cvars(2);
    cvars[0].name = "render.width";
    cvars[0].description = "Window width";
    cvars[1].name = "sim.tick_rate";
    cvars[1].description = "Simulation ticks per second";
    CHECK(filterCVars(cvars, "").size() == 2);
    CHECK(filterCVars(cvars, "WIDTH").size() == 1);
    CHECK(filterCVars(cvars, "ticks")[0]->name == "sim.tick_rate");
    CHECK(filterCVars(cvars, "zzz").empty());
}

TEST_CASE("Log history: lines come back by serial and the category names are listed") {
    logWrite(stokLogCategoryConsoleTest, LogLevel::Info, __FILE__, __LINE__, "first");
    std::vector<LogEntry> all;
    logHistory(0, all);
    REQUIRE_FALSE(all.empty());
    const uint64_t mark = all.back().serial;
    logWrite(stokLogCategoryConsoleTest, LogLevel::Warn, __FILE__, __LINE__, "second");
    std::vector<LogEntry> fresh;
    logHistory(mark, fresh);
    REQUIRE(fresh.size() >= 1);
    CHECK(fresh.back().message == "second");
    CHECK(fresh.back().category == "consoletest_history");
    CHECK(fresh.back().level == LogLevel::Warn);
    CHECK(fresh.back().serial > mark);
    const auto names = logCategoryNames();
    CHECK(std::find(names.begin(), names.end(), "consoletest_history") != names.end());
}
