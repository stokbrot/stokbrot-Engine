#include "stok/core/log.hpp"

#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

STOK_DEFINE_LOG_CATEGORY(Core, "core")
STOK_DEFINE_LOG_CATEGORY(Assert, "assert")

namespace stok {

namespace {

spdlog::level::level_enum toSpdlog(LogLevel level) {
    switch (level) {
    case LogLevel::Trace: return spdlog::level::trace;
    case LogLevel::Debug: return spdlog::level::debug;
    case LogLevel::Info: return spdlog::level::info;
    case LogLevel::Warn: return spdlog::level::warn;
    case LogLevel::Error: return spdlog::level::err;
    case LogLevel::Critical: return spdlog::level::critical;
    case LogLevel::Off: break;
    }
    return spdlog::level::off;
}

// warn and above go to stderr, everything else to stdout
class ConsoleSink final : public spdlog::sinks::base_sink<std::mutex> {
  public:
    std::atomic<bool> enabled{true};

  protected:
    void sink_it_(const spdlog::details::log_msg &msg) override {
        if (!enabled) {
            return;
        }
        spdlog::memory_buf_t formatted;
        formatter_->format(msg, formatted);
        std::FILE *stream = msg.level >= spdlog::level::warn ? stderr : stdout;
        std::fwrite(formatted.data(), 1, formatted.size(), stream);
        std::fflush(stream);
    }
    void flush_() override {
        std::fflush(stdout);
        std::fflush(stderr);
    }
};

struct State {
    std::mutex mutex; // guards `logger` and `fileSinks`
    std::shared_ptr<ConsoleSink> console = std::make_shared<ConsoleSink>();
    std::vector<spdlog::sink_ptr> fileSinks;
    std::shared_ptr<spdlog::logger> logger;
    std::vector<LogCategory *> categories; // registered categories, for setting levels by name
    std::atomic<int64_t> warnings{0}, errors{0}, critical{0};
    std::mutex historyMutex; // guards `history` and `nextSerial`
    std::deque<LogEntry> history;
    uint64_t nextSerial = 1;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

    State() { rebuildLogger(); }

    // call with the mutex held (or from the constructor)
    void rebuildLogger() {
        std::vector<spdlog::sink_ptr> sinks{console};
        sinks.insert(sinks.end(), fileSinks.begin(), fileSinks.end());
        logger = std::make_shared<spdlog::logger>("stok", sinks.begin(), sinks.end());
        logger->set_level(spdlog::level::trace); // categories do the filtering
        logger->set_pattern("[%T.%e] %v"); // the level name is part of the message (see logWrite)
        logger->flush_on(spdlog::level::warn);
    }
};

State &state() {
    static State instance;
    return instance;
}

std::string baseName(const char *file) {
    std::string name = file ? file : "";
    const size_t slash = name.find_last_of("/\\");
    return slash == std::string::npos ? name : name.substr(slash + 1);
}

} // namespace

const char *logLevelName(LogLevel level) {
    switch (level) {
    case LogLevel::Trace: return "trace";
    case LogLevel::Debug: return "debug";
    case LogLevel::Info: return "info";
    case LogLevel::Warn: return "warn";
    case LogLevel::Error: return "error";
    case LogLevel::Critical: return "critical";
    case LogLevel::Off: return "off";
    }
    return "?";
}

bool parseLogLevel(std::string_view text, LogLevel &out) {
    std::string lower(text);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (int i = 0; i <= static_cast<int>(LogLevel::Off); ++i) {
        if (lower == logLevelName(static_cast<LogLevel>(i))) {
            out = static_cast<LogLevel>(i);
            return true;
        }
    }
    return false;
}

LogCategory::LogCategory(const char *name, LogLevel level)
    : name_(name), level_(static_cast<int>(level)) {
    State &s = state();
    std::lock_guard lock(s.mutex);
    s.categories.push_back(this);
}

bool logSetCategoryLevel(std::string_view category, LogLevel level, std::string *error) {
    State &s = state();
    std::lock_guard lock(s.mutex);
    bool found = false;
    for (LogCategory *c : s.categories) {
        if (category == "*" || category == c->name()) {
            c->setLevel(level);
            found = true;
        }
    }
    if (!found && error) {
        std::string known;
        for (const LogCategory *c : s.categories) {
            known += (known.empty() ? "" : ", ") + std::string(c->name());
        }
        *error = "unknown log category '" + std::string(category) + "' (known: " + known + ")";
    }
    return found;
}

void logWrite(const LogCategory &category, LogLevel level, const char *file, int line,
              std::string_view message) {
    if (!category.enabled(level) || level == LogLevel::Off) {
        return;
    }
    State &s = state();
    if (level == LogLevel::Warn) {
        ++s.warnings;
    } else if (level == LogLevel::Error) {
        ++s.errors;
    } else if (level == LogLevel::Critical) {
        ++s.critical;
    }

    // our own level names ("warn", not spdlog's "warning") so output matches --log-level
    std::string text = "[" + std::string(logLevelName(level)) + "] [" + category.name() + "] " +
                       std::string(message);
    // asserts already put a clickable "file(line)" in their message
    if (level >= LogLevel::Error && &category != &stokLogCategoryAssert) {
        text += " (" + baseName(file) + ":" + std::to_string(line) + ")";
    }
    std::shared_ptr<spdlog::logger> logger;
    {
        std::lock_guard lock(s.mutex);
        logger = s.logger;
    }
    logger->log(toSpdlog(level), text);

    std::lock_guard lock(s.historyMutex);
    LogEntry entry;
    entry.serial = s.nextSerial++;
    entry.level = level;
    entry.category = category.name();
    entry.message = std::string(message);
    entry.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - s.start).count();
    s.history.push_back(std::move(entry));
    if (s.history.size() > LOG_HISTORY_CAPACITY) {
        s.history.pop_front();
    }
}

void logHistory(uint64_t afterSerial, std::vector<LogEntry> &out) {
    State &s = state();
    std::lock_guard lock(s.historyMutex);
    for (const LogEntry &entry : s.history) {
        if (entry.serial > afterSerial) {
            out.push_back(entry);
        }
    }
}

std::vector<std::string> logCategoryNames() {
    State &s = state();
    std::lock_guard lock(s.mutex);
    std::vector<std::string> names;
    for (const LogCategory *c : s.categories) {
        names.emplace_back(c->name());
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

bool logAddFileSink(const std::filesystem::path &path, std::string *error) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            if (error) {
                *error = "cannot create folder " + path.parent_path().string() + ": " + ec.message();
            }
            return false;
        }
    }
    spdlog::sink_ptr sink;
    try {
        sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path.string(), /*truncate=*/true);
    } catch (const spdlog::spdlog_ex &e) {
        if (error) {
            *error = "cannot open log file " + path.string() + ": " + e.what();
        }
        return false;
    }
    State &s = state();
    std::lock_guard lock(s.mutex);
    s.fileSinks.push_back(std::move(sink));
    s.rebuildLogger();
    return true;
}

void logRemoveFileSinks() {
    State &s = state();
    std::lock_guard lock(s.mutex);
    s.fileSinks.clear();
    s.rebuildLogger();
}

void logFlush() {
    State &s = state();
    std::shared_ptr<spdlog::logger> logger;
    {
        std::lock_guard lock(s.mutex);
        logger = s.logger;
    }
    logger->flush();
}

void logSetConsoleEnabled(bool enabled) { state().console->enabled = enabled; }

LogCounts logCounts() {
    State &s = state();
    return {s.warnings.load(), s.errors.load(), s.critical.load()};
}

} // namespace stok
