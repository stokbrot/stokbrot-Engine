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

    // an integer cvar restricted to [low, high]
    auto ranged = [&](const char *name, int64_t defaultValue, const char *description, uint32_t flags, int64_t low, int64_t high) {
        registry.add<int64_t>(name, defaultValue, description, flags,
                              [low, high](const CVarValue &value) -> std::string {
                                  const int64_t v = std::get<int64_t>(value);
                                  return (v >= low && v <= high) ? std::string()
                                                                 : "must be between " + std::to_string(low) + " and " +
                                                                       std::to_string(high) + ", got " + std::to_string(v);
                              });
    };
    ranged("sim.tick_rate", 60, "Simulation ticks per second (the project setting fixedTickRate sets it too; read at startup)",
           CVAR_READ_ONLY, 1, 1000);
    ranged("sim.max_frame_time_ms", 250, "Longest frame time that is simulated, in ms; longer frames are clamped (read at startup)",
           CVAR_READ_ONLY, 1, 5000);
    ranged("app.background_sleep_ms", 50, "Sleep per loop iteration while the window is minimized or unfocused, in ms", CVAR_NONE, 0, 1000);
    registry.add<double>("render.max_fps", 0.0,
                         "Frame limiter in real-time runs, frames per second; 0 = off (a presenting run is then paced by gpu.present_mode). Task 10.10: sleeps, then spins the last 1.5 ms",
                         CVAR_NONE, [](const CVarValue &value) -> std::string {
                             const double v = std::get<double>(value);
                             return (v == 0.0 || (v >= 10.0 && v <= 1000.0)) ? std::string() : "must be 0 or between 10 and 1000, got " + std::to_string(v);
                         });
    ranged("app.frame_sleep_ms", 1,
           "Sleep after every real-time frame that is not presented to a window (headless runs), in ms; a presenting run is paced by gpu.present_mode", CVAR_NONE, 0, 100);

    auto deadzone = [&](const char *name, double defaultValue, const char *description) {
        registry.add<double>(name, defaultValue, description, CVAR_SAVED, [](const CVarValue &value) -> std::string {
            const double v = std::get<double>(value);
            return (v >= 0.0 && v <= 0.95) ? std::string() : "must be between 0 and 0.95, got " + std::to_string(v);
        });
    };
    deadzone("input.gamepad_deadzone", 0.15, "Radius of the gamepad stick dead zone, 0 to 0.95 (the stick reads zero inside it)");
    deadzone("input.trigger_deadzone", 0.05, "Dead zone of the gamepad triggers, 0 to 0.95");

    registry.add<int64_t>("mem.frame_arena_kib", 1024, "Size of the per-frame arena in KiB (read at startup)",
                          CVAR_READ_ONLY, [](const CVarValue &value) -> std::string {
                              const int64_t kib = std::get<int64_t>(value);
                              return (kib >= 1 && kib <= 1024 * 1024) ? std::string()
                                                                      : "must be between 1 and 1048576 KiB, got " + std::to_string(kib);
                          });
}

} // namespace stok
