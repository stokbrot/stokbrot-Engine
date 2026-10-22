#pragma once

#include "stok/core/export.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

// Logging with categories and levels.
//
//   // my_system.cpp
//   STOK_DEFINE_LOG_CATEGORY(MySystem, "mysystem")      // once per category, in one .cpp
//   STOK_LOG_INFO(MySystem, "loaded {} meshes", count)  // std::format syntax, format string required
//
//   // my_system.hpp, if other files log to the category too
//   STOK_DECLARE_LOG_CATEGORY(MySystem)
//
// Lines go to the console (warn and above on stderr, the rest on stdout) and to every file sink
// added with logAddFileSink(). All functions are thread-safe.

namespace stok {

enum class LogLevel : int { Trace, Debug, Info, Warn, Error, Critical, Off };

STOK_API const char *logLevelName(LogLevel level);
// Case-insensitive: trace, debug, info, warn, error, critical, off.
STOK_API bool parseLogLevel(std::string_view text, LogLevel &out);

// A named switch with its own minimum level. Declare one with the macros below (static storage);
// every category registers itself so its level can be changed by name.
class STOK_API LogCategory {
  public:
    explicit LogCategory(const char *name, LogLevel level = LogLevel::Info);
    LogCategory(const LogCategory &) = delete;
    LogCategory &operator=(const LogCategory &) = delete;

    const char *name() const { return name_; }
    LogLevel level() const { return static_cast<LogLevel>(level_.load(std::memory_order_relaxed)); }
    void setLevel(LogLevel level) { level_.store(static_cast<int>(level), std::memory_order_relaxed); }
    bool enabled(LogLevel level) const { return level >= this->level(); }

  private:
    const char *name_;
    std::atomic<int> level_;
};

// Sets one category by name, or every category with "*". Returns false (and fills `error`) if no
// category has that name.
STOK_API bool logSetCategoryLevel(std::string_view category, LogLevel level, std::string *error);

// Writes the line if the category allows `level`. Prefer the macros, which skip formatting
// the message when the level is disabled.
STOK_API void logWrite(const LogCategory &category, LogLevel level, const char *file, int line,
                       std::string_view message);

// Adds a log file (truncated, parent folders created). Returns false and fills `error` on failure.
STOK_API bool logAddFileSink(const std::filesystem::path &path, std::string *error);
STOK_API void logRemoveFileSinks();
STOK_API void logFlush(); // warn and above are flushed automatically
STOK_API void logSetConsoleEnabled(bool enabled);

// The last LOG_HISTORY_CAPACITY lines that were written (any thread), oldest first, for in-app consoles. `serial` counts up from 1 and never
// repeats, so a reader asks for "everything after the last serial I saw".
inline constexpr size_t LOG_HISTORY_CAPACITY = 4000;
struct LogEntry {
    uint64_t serial = 0;
    LogLevel level = LogLevel::Info;
    std::string category;
    std::string message; // without level and category
    double seconds = 0.0; // since the first log call
};
STOK_API void logHistory(uint64_t afterSerial, std::vector<LogEntry> &out); // appends the entries with serial > afterSerial
STOK_API std::vector<std::string> logCategoryNames();

struct LogCounts {
    int64_t warnings = 0;
    int64_t errors = 0;
    int64_t critical = 0;
};
STOK_API LogCounts logCounts(); // lines written since startup, for the stats file

} // namespace stok

// A category defined in the same binary that declares it (a game module's own); the engine's own categories use the _ENGINE form so they are
// imported from the engine DLL (Task 8.1).
#define STOK_DECLARE_LOG_CATEGORY(Name) extern ::stok::LogCategory stokLogCategory##Name;
#define STOK_DECLARE_ENGINE_LOG_CATEGORY(Name) extern STOK_API ::stok::LogCategory stokLogCategory##Name;
#define STOK_DEFINE_LOG_CATEGORY(Name, text) ::stok::LogCategory stokLogCategory##Name(text);

#define STOK_LOG(Name, level, ...)                                                                 \
    do {                                                                                           \
        if (stokLogCategory##Name.enabled(level)) {                                                \
            ::stok::logWrite(stokLogCategory##Name, level, __FILE__, __LINE__,                     \
                             std::format(__VA_ARGS__));                                            \
        }                                                                                          \
    } while (false)

#define STOK_LOG_TRACE(Name, ...) STOK_LOG(Name, ::stok::LogLevel::Trace, __VA_ARGS__)
#define STOK_LOG_DEBUG(Name, ...) STOK_LOG(Name, ::stok::LogLevel::Debug, __VA_ARGS__)
#define STOK_LOG_INFO(Name, ...) STOK_LOG(Name, ::stok::LogLevel::Info, __VA_ARGS__)
#define STOK_LOG_WARN(Name, ...) STOK_LOG(Name, ::stok::LogLevel::Warn, __VA_ARGS__)
#define STOK_LOG_ERROR(Name, ...) STOK_LOG(Name, ::stok::LogLevel::Error, __VA_ARGS__)
#define STOK_LOG_CRITICAL(Name, ...) STOK_LOG(Name, ::stok::LogLevel::Critical, __VA_ARGS__)

// Built-in categories.
STOK_DECLARE_ENGINE_LOG_CATEGORY(Core)   // "core": engine core services
STOK_DECLARE_ENGINE_LOG_CATEGORY(Assert) // "assert": failed STOK_ASSERT / STOK_VERIFY
