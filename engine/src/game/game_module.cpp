#include "stok/game/game_module.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/version.hpp"
#include "stok/scene/data_reflection.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <map>
#include <system_error>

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
    std::vector<std::string> before;
    for (const ComponentInfo *info : types.components()) {
        before.push_back(info->name);
    }
    std::vector<std::string> structsBefore;
    for (const DataTypeInfo *info : types.structs()) {
        structsBefore.push_back(info->name);
    }
    api_->registerTypes(types);
    structNames_.clear();
    for (const DataTypeInfo *info : types.structs()) {
        if (std::find(structsBefore.begin(), structsBefore.end(), info->name) == structsBefore.end()) {
            structNames_.push_back(info->name);
        }
    }
    componentNames_.clear();
    for (const ComponentInfo *info : types.components()) {
        if (std::find(before.begin(), before.end(), info->name) == before.end()) {
            componentNames_.push_back(info->name);
        }
    }
    componentCount_ = componentNames_.size();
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

void GameModule::teardown(World &world, TypeRegistry &types) {
    STOK_PROFILE_ZONE("GameModule::teardown");
    for (const auto &[stage, name] : systems_) {
        world.removeSystem(stage, name);
    }
    systems_.clear();
    for (const std::string &name : componentNames_) {
        if (const ComponentInfo *info = types.find(name)) {
            if (info->dropStorage) {
                info->dropStorage(world.registry());
            }
        }
        types.removeComponent(name);
    }
    componentNames_.clear();
    for (const std::string &name : structNames_) { // data structs hold accessors into the library too (Task 8.4)
        types.removeStruct(name);
    }
    structNames_.clear();
    componentCount_ = 0;
    shutdown();
    library_.close();
    api_ = nullptr;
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

// GameModuleHost (Task 8.3) ----------------------------------------------------------------------------------------------------------------

namespace {

constexpr int64_t POLL_INTERVAL_NANOSECONDS = 250'000'000;

int64_t nowNanoseconds() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// What one component of one entity held: its fields by name.
struct SavedComponent {
    Entity entity = entt::null;
    std::vector<std::pair<std::string, FieldValue>> values;
};
using SavedComponents = std::map<std::string, std::vector<SavedComponent>>;

SavedComponents saveComponents(const World &world, const TypeRegistry &types, const std::vector<std::string> &names) {
    SavedComponents saved;
    const entt::registry &registry = world.registry();
    for (const std::string &name : names) {
        const ComponentInfo *info = types.find(name);
        if (!info) {
            continue;
        }
        std::vector<SavedComponent> &list = saved[name];
        for (const Entity entity : registry.view<entt::entity>()) {
            if (!info->has(registry, entity)) {
                continue;
            }
            SavedComponent item;
            item.entity = entity;
            const void *component = info->getConst(registry, entity);
            for (const FieldInfo &field : info->fields) {
                item.values.emplace_back(field.name, field.get(component));
            }
            list.push_back(std::move(item));
        }
    }
    return saved;
}

// Writes saved values into the new module's components. A component or field the new module no longer has is dropped (counted).
size_t restoreComponents(World &world, const TypeRegistry &types, const SavedComponents &saved, size_t *dropped) {
    size_t restored = 0;
    for (const auto &[name, list] : saved) {
        const ComponentInfo *info = types.find(name);
        if (!info) {
            *dropped += list.size();
            continue;
        }
        for (const SavedComponent &item : list) {
            if (!world.valid(item.entity)) {
                continue;
            }
            info->add(world.registry(), item.entity);
            void *component = info->get(world.registry(), item.entity);
            for (const auto &[fieldName, value] : item.values) {
                const FieldInfo *field = info->findField(fieldName);
                std::string ignored;
                if (!field || !component || !field->set(component, value, &ignored)) {
                    ++*dropped;
                }
            }
            ++restored;
        }
    }
    return restored;
}

} // namespace

GameModuleHost::GameModuleHost(std::filesystem::path file, std::filesystem::path shadowRoot) : file_(std::move(file)), shadowRoot_(std::move(shadowRoot)) {
    // copies of earlier runs are garbage; one that is still loaded by another process cannot be deleted and stays
    std::error_code ec;
    std::filesystem::remove_all(shadowRoot_, ec);
}

GameModuleHost::~GameModuleHost() = default; // the module (and its library) stay until the process ends, see GameModule::~GameModule

GameModuleHost::Signature GameModuleHost::signatureOf() const {
    Signature signature;
    std::error_code ec;
    const auto size = std::filesystem::file_size(file_, ec);
    if (ec) {
        return signature;
    }
    const auto time = std::filesystem::last_write_time(file_, ec);
    if (ec) {
        return signature;
    }
    signature.exists = true;
    signature.size = static_cast<uint64_t>(size);
    signature.time = static_cast<int64_t>(time.time_since_epoch().count());
    return signature;
}

std::filesystem::path GameModuleHost::makeShadow(std::string *error) {
    namespace fs = std::filesystem;
    const fs::path directory = shadowRoot_ / std::format("load_{}", ++serial_);
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec) {
        *error = std::format("cannot create {}: {}", directory.string(), ec.message());
        return {};
    }
    const fs::path copy = directory / file_.filename();
    fs::copy_file(file_, copy, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        *error = std::format("cannot copy {} to {}: {}", file_.string(), copy.string(), ec.message());
        return {};
    }
    // The module's debug file keeps its name (the module records it): next to the copy, a debugger finds this one and never locks the build's.
    fs::path pdb = file_;
    pdb.replace_extension(".pdb");
    if (fs::exists(pdb, ec)) {
        fs::copy_file(pdb, directory / pdb.filename(), fs::copy_options::overwrite_existing, ec); // best effort
    }
    return copy;
}

bool GameModuleHost::load(TypeRegistry &types, World &world, std::string *error) {
    const Signature signature = signatureOf();
    std::string message;
    auto fail = [&](std::string text) {
        STOK_LOG_ERROR(GameLog, "game module refused: {}", text);
        if (error) {
            *error = std::move(text);
        }
        module_.reset();
        return false;
    };
    if (!signature.exists) {
        ++g_refused;
        return fail(std::format("{}: the game module file does not exist", file_.string()));
    }
    const std::filesystem::path copy = makeShadow(&message);
    if (copy.empty()) {
        ++g_refused;
        return fail(message);
    }
    module_ = GameModule::open(copy, &message); // counts and logs its own refusal
    if (!module_) {
        if (error) {
            *error = message;
        }
        return false;
    }
    if (!module_->registerTypes(types, &message) || !module_->registerSystems(world, &message)) {
        module_->teardown(world, types);
        ++g_refused;
        return fail(message);
    }
    shadowFile_ = copy;
    loaded_ = signature;
    seen_ = signature;
    return true;
}

bool GameModuleHost::changed() {
    const int64_t now = nowNanoseconds();
    if (now < nextPollNanoseconds_) {
        return false;
    }
    nextPollNanoseconds_ = now + POLL_INTERVAL_NANOSECONDS;
    const Signature current = signatureOf();
    const bool stable = current == seen_;
    seen_ = current;
    if (!current.exists || !stable || current == loaded_) {
        return false;
    }
    return !(failedValid_ && current == failed_);
}

bool GameModuleHost::reload(TypeRegistry &types, World &world, std::string *error) {
    STOK_PROFILE_ZONE("GameModuleHost::reload");
    const auto started = std::chrono::steady_clock::now();
    auto fail = [&](std::string text, const Signature &signature) {
        ++failures_;
        failed_ = signature;
        failedValid_ = true;
        STOK_LOG_ERROR(GameLog, "game module reload failed, the previous module stays: {}", text);
        if (error) {
            *error = std::move(text);
        }
        return false;
    };
    if (!module_) {
        return fail("no module is loaded", signatureOf());
    }
    const Signature signature = signatureOf();
    if (!signature.exists) {
        return fail(std::format("{}: the game module file does not exist", file_.string()), signature);
    }
    std::string message;
    // 1. the new version, from a copy of its own: it must open and match the engine before anything of the old one is touched
    const std::filesystem::path copy = makeShadow(&message);
    if (copy.empty()) {
        return fail(message, signature);
    }
    std::unique_ptr<GameModule> next = GameModule::open(copy, &message);
    if (!next) {
        return fail(message, signature);
    }
    // 2. keep what the old module's components held, then remove the old module completely
    const SavedComponents saved = saveComponents(world, types, module_->componentNames());
    const std::filesystem::path oldFile = shadowFile_;
    module_->teardown(world, types);
    module_.reset();
    // 3. register the new one and give the values back
    if (next->registerTypes(types, &message) && next->registerSystems(world, &message)) {
        size_t dropped = 0;
        const size_t restored = restoreComponents(world, types, saved, &dropped);
        module_ = std::move(next);
        shadowFile_ = copy;
        loaded_ = signature;
        failedValid_ = false;
        ++reloads_;
        lastReloadMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        STOK_LOG_INFO(GameLog, "game module '{}' reloaded in {:.1f} ms: {} component(s) restored, {} value(s) dropped, {} system(s)", module_->name(),
                      lastReloadMs_, restored, dropped, module_->systemCount());
        return true;
    }
    // the new module did not register cleanly: take it out again and put the old one back from its own copy
    next->teardown(world, types);
    next.reset();
    std::string restoreError;
    module_ = GameModule::open(oldFile, &restoreError);
    if (module_ && module_->registerTypes(types, &restoreError) && module_->registerSystems(world, &restoreError)) {
        size_t dropped = 0;
        restoreComponents(world, types, saved, &dropped);
        return fail(message, signature);
    }
    STOK_LOG_ERROR(GameLog, "the previous game module could not be put back either: {}", restoreError);
    module_.reset();
    return fail(message + " (and the previous module could not be restored: " + restoreError + ")", signature);
}

bool GameModuleHost::poll(TypeRegistry &types, World &world) {
    if (!module_ || !changed()) {
        return false;
    }
    std::string error;
    return reload(types, world, &error);
}

void GameModuleHost::publishStats(FrameStats &out) const {
    out.setCounter("game.module.reloads", reloads_);
    out.setCounter("game.module.reload_failures", failures_);
    out.setCounter("game.module.last_reload_us", static_cast<int64_t>(lastReloadMs_ * 1000.0));
}

void registerGameCVars(CVarRegistry &registry) {
    if (registry.exists("game.hot_reload")) {
        return;
    }
    registry.add<bool>("game.hot_reload", false, "Watch the game module file and reload it while the program runs, keeping component values (Task 8.3; read when the program starts)");
    registry.add<bool>("game.start_menu", false, "Open the main menu when the game starts instead of playing at once (Task 9.6)");
    registry.add<double>("game.recoil_scale", 1.0, "Multiplies the weapon camera kick (Task 9.8); 0 = no recoil", CVAR_SAVED);
    registry.add<std::string>("game.load_slot", "", "Load this save slot when the game starts (Task 9.7); empty: start fresh");
    registry.add<int64_t>("game.exit_after_reloads", 0, "Test aid: the player exits once this many module reloads happened, successful or not; 0 = never",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              return std::get<int64_t>(value) >= 0 ? std::string() : "must not be negative";
                          });
}

void publishGameModuleStats(FrameStats &out) {
    out.setCounter("game.module.opened", g_opened.load());
    out.setCounter("game.module.refused", g_refused.load());
}

} // namespace stok
