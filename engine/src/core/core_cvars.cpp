#include "stok/core/cvar.hpp"

#include "stok/core/log.hpp"

#include <string>

namespace stok {

void registerCoreCVars(CVarRegistry &registry) {
    if (registry.exists("log.level")) {
        return;
    }
    const CVar<std::string> logLevel = registry.add<std::string>(
        "log.level", "info", "Minimum level of every log category: trace, debug, info, warn, error, critical, off",
        CVAR_SAVED, [](const CVarValue &value) -> std::string {
            LogLevel level = LogLevel::Info;
            if (parseLogLevel(std::get<std::string>(value), level)) {
                return {};
            }
            return "expects trace, debug, info, warn, error, critical or off, got '" +
                   std::get<std::string>(value) + "'";
        });
    logLevel.onChange([](const std::string &value) {
        LogLevel level = LogLevel::Info;
        if (parseLogLevel(value, level)) {
            logSetCategoryLevel("*", level, nullptr);
        }
    });

    registry.add("jobs.single_threaded", false,
                 "Run every job inline on the calling thread (a debugging aid: results must not change)");
    registry.add<int64_t>("jobs.threads", 0, "Threads that run jobs, including the main thread; 0 = all hardware threads (read at startup)",
                          CVAR_READ_ONLY, [](const CVarValue &value) -> std::string {
                              const int64_t threads = std::get<int64_t>(value);
                              return (threads >= 0 && threads <= 256) ? std::string()
                                                                      : "must be between 0 and 256, got " + std::to_string(threads);
                          });

    registry.add<int64_t>("mem.frame_arena_kib", 1024, "Size of the per-frame arena in KiB (read at startup)",
                          CVAR_READ_ONLY, [](const CVarValue &value) -> std::string {
                              const int64_t kib = std::get<int64_t>(value);
                              return (kib >= 1 && kib <= 1024 * 1024) ? std::string()
                                                                      : "must be between 1 and 1048576 KiB, got " + std::to_string(kib);
                          });
}

} // namespace stok
