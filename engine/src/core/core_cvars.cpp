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

    registry.add<int64_t>("mem.frame_arena_kib", 1024, "Size of the per-frame arena in KiB (read at startup)",
                          CVAR_READ_ONLY, [](const CVarValue &value) -> std::string {
                              const int64_t kib = std::get<int64_t>(value);
                              return (kib >= 1 && kib <= 1024 * 1024) ? std::string()
                                                                      : "must be between 1 and 1048576 KiB, got " + std::to_string(kib);
                          });
}

} // namespace stok
