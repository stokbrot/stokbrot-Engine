#include "stok/core/cvar.hpp"

#include "stok/core/log.hpp"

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
}

} // namespace stok
