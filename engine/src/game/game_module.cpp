#include "stok/game/game_module.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/version.hpp"

#include <atomic>
#include <cstring>
#include <format>

namespace stok {

STOK_DEFINE_LOG_CATEGORY(GameLog, "game")

namespace {

std::atomic<int64_t> g_opened{0};
std::atomic<int64_t> g_refused{0};

struct Version {
    int major = 0;
    int minor = 0;
    bool valid = false;
};

Version parseVersion(const char *text) {
    Version version;
    if (!text) {
        return version;
    }
    int parts[3] = {0, 0, 0};
    int index = 0;
    bool digits = false;
    for (const char *c = text;; ++c) {
        if (*c >= '0' && *c <= '9') {
            parts[index] = parts[index] * 10 + (*c - '0');
            digits = true;
        } else if ((*c == '.' && index < 2) || *c == '\0') {
            if (!digits) {
                return version;
            }
            if (*c == '\0') {
                version.valid = index == 2;
                break;
            }
            ++index;
            digits = false;
        } else {
            return version;
        }
    }
    version.major = parts[0];
    version.minor = parts[1];
    return version;
}

// Same rule as projects (project.cpp): while the engine is 0.x, major.minor must match exactly; from 1.0 the major must match and the module's
// minor must not exceed the engine's. Patch levels never matter.
bool versionsCompatible(const Version &engine, const Version &module) {
    if (engine.major == 0) {
        return module.major == 0 && module.minor == engine.minor;
    }
    return module.major == engine.major && module.minor <= engine.minor;
}

bool validName(const std::string &name) {
    if (name.empty()) {
        return false;
    }
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

} // namespace

SystemRegistrar::SystemRegistrar(World &world, std::string moduleName) : world_(world), moduleName_(std::move(moduleName)) {}

bool SystemRegistrar::add(Stage stage, std::string_view name, SystemFunction function) {
    std::string full = moduleName_ + "." + std::string(name);
    if (!world_.addSystem(stage, full, std::move(function))) {
        ++refused_;
        STOK_LOG_ERROR(GameLog, "module '{}': system '{}' in stage {} was refused (duplicate name, or the world is already running)", moduleName_,
                       full, stageName(stage));
        return false;
    }
    added_.emplace_back(stage, std::move(full));
    return true;
}

const char *engineBuildConfig() {
    return STOK_MODULE_BUILD_CONFIG;
}

bool validateGameModuleApi(const GameModuleApi &api, std::string *error) {
    auto fail = [&](std::string message) {
        if (error) {
            *error = std::move(message);
        }
        return false;
    };
    // structSize and apiVersion are the first two fields: they can be read even from a table of another layout.
    if (api.structSize < 2 * sizeof(uint32_t)) {
        return fail(std::format("the module's table is malformed (struct size {})", api.structSize));
    }
    if (api.apiVersion != GAME_MODULE_API_VERSION) {
        return fail(std::format("the module was built for game module API version {}, this engine implements version {}", api.apiVersion,
                                GAME_MODULE_API_VERSION));
    }
    if (api.structSize < sizeof(GameModuleApi)) {
        return fail(std::format("the module's table is too small (struct size {}, the engine needs {})", api.structSize, sizeof(GameModuleApi)));
    }
    if (!api.name || !validName(api.name)) {
        return fail("the module has no valid name (letters, digits, '_' and '-' only)");
    }
    if (!api.engineVersion || !api.buildConfig) {
        return fail("the module does not say which engine version and build configuration it was built with");
    }
    const Version moduleVersion = parseVersion(api.engineVersion);
    if (!moduleVersion.valid) {
        return fail(std::format("the module's engine version '{}' is not major.minor.patch", api.engineVersion));
    }
    if (!versionsCompatible(parseVersion(engineVersion()), moduleVersion)) {
        return fail(std::format("the module was built against engine {}, this is engine {} (rebuild the module)", api.engineVersion, engineVersion()));
    }
    if (std::strcmp(api.buildConfig, engineBuildConfig()) != 0) {
        return fail(std::format("the module was built as '{}', the engine as '{}' (a module must be built in the same configuration)",
                                api.buildConfig, engineBuildConfig()));
    }
    return true;
}

GameModule::~GameModule() {
    shutdown();
    library_.detach(); // see the header: objects of the module's code are still alive in the world
}

std::unique_ptr<GameModule> GameModule::open(const std::filesystem::path &file, std::string *error) {
    STOK_PROFILE_ZONE("GameModule::open");
    auto refuse = [&](std::string message) -> std::unique_ptr<GameModule> {
        ++g_refused;
        STOK_LOG_ERROR(GameLog, "game module refused: {}", message);
        if (error) {
            *error = std::move(message);
        }
        return nullptr;
    };

    std::string openError;
    DynamicLibrary library = DynamicLibrary::open(file, &openError);
    if (!library.valid()) {
        return refuse(std::move(openError));
    }
    using EntryFunction = const GameModuleApi *(*)();
    const auto entry = reinterpret_cast<EntryFunction>(library.symbol(STOK_GAME_MODULE_ENTRY_NAME));
    if (!entry) {
        return refuse(std::format("{}: not a game module: it does not export {}", file.string(), STOK_GAME_MODULE_ENTRY_NAME));
    }
    const GameModuleApi *api = entry();
    if (!api) {
        return refuse(std::format("{}: {} returned no table", file.string(), STOK_GAME_MODULE_ENTRY_NAME));
    }
    std::string why;
    if (!validateGameModuleApi(*api, &why)) {
        return refuse(std::format("{}: {}", file.string(), why));
    }

    std::unique_ptr<GameModule> module(new GameModule());
    module->library_ = std::move(library);
    module->api_ = api;
    module->name_ = api->name;
    ++g_opened;
    STOK_LOG_INFO(GameLog, "game module '{}' opened from {}", module->name_, file.string());
    return module;
}

bool GameModule::registerTypes(TypeRegistry &types, std::string *error) {
    STOK_PROFILE_ZONE("GameModule::registerTypes");
    if (!api_->registerTypes) {
        return true;
    }
    const size_t errorsBefore = types.errors().size();
    const size_t componentsBefore = types.components().size();
    api_->registerTypes(types);
    componentCount_ = types.components().size() - componentsBefore;
    if (types.errors().size() > errorsBefore) {
        std::string message = std::format("module '{}' registered types the registry refused:", name_);
        for (size_t i = errorsBefore; i < types.errors().size(); ++i) {
            message += "\n  " + types.errors()[i];
        }
        if (error) {
            *error = std::move(message);
        }
        return false;
    }
    STOK_LOG_INFO(GameLog, "module '{}' registered {} component type(s)", name_, componentCount_);
    return true;
}

bool GameModule::registerSystems(World &world, std::string *error) {
    STOK_PROFILE_ZONE("GameModule::registerSystems");
    if (!api_->registerSystems) {
        return true;
    }
    SystemRegistrar registrar(world, name_);
    api_->registerSystems(registrar);
    systems_ = registrar.added();
    if (registrar.refused() > 0) {
        if (error) {
            *error = std::format("module '{}': {} system(s) were refused (see the log)", name_, registrar.refused());
        }
        return false;
    }
    STOK_LOG_INFO(GameLog, "module '{}' registered {} system(s)", name_, systems_.size());
    return true;
}

void GameModule::shutdown() {
    if (shutDown_ || !api_) {
        return;
    }
    shutDown_ = true;
    if (api_->onShutdown) {
        api_->onShutdown();
    }
}

void GameModule::publishStats(FrameStats &out) const {
    out.setCounter("game.module.loaded", 1);
    out.setCounter("game.module.components", static_cast<int64_t>(componentCount_));
    out.setCounter("game.module.systems", static_cast<int64_t>(systems_.size()));
}

std::filesystem::path findGameModuleFile(const Project &project, const std::vector<std::filesystem::path> &directories) {
    const auto setting = project.setting("gameModule");
    if (!setting) {
        return {};
    }
    const std::string *name = std::get_if<std::string>(&*setting);
    if (!name || !validName(*name)) {
        STOK_LOG_ERROR(GameLog, "project '{}': settings.gameModule must be a plain module name (letters, digits, '_' and '-')", project.name());
        return {};
    }
#if defined(_WIN32)
    const std::string fileName = *name + ".dll";
#else
    const std::string fileName = "lib" + *name + ".so";
#endif
    for (const auto &directory : directories) {
        const std::filesystem::path candidate = directory / fileName;
        std::error_code ec;
        if (std::filesystem::exists(candidate, ec)) {
            return candidate;
        }
    }
    return directories.empty() ? std::filesystem::path(fileName) : directories.front() / fileName;
}

void publishGameModuleStats(FrameStats &out) {
    out.setCounter("game.module.opened", g_opened.load());
    out.setCounter("game.module.refused", g_refused.load());
}

} // namespace stok
