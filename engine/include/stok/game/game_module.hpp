#pragma once

#include "stok/core/cvar.hpp"
#include "stok/core/export.hpp"
#include "stok/core/project.hpp"
#include "stok/platform/dynamic_library.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Game modules (Task 8.2, decision 061): game code in its own shared library, built against the public headers only. The engine owns all
// state (the World, the TypeRegistry, assets, physics); a module owns code: it registers components (reflection) and systems and nothing else.
//
//   // projects/mygame/code/module.cpp
//   static void registerTypes(stok::TypeRegistry &types) { types.registerComponent<Health>("mygame.Health").field(...); }
//   static void registerSystems(stok::SystemRegistrar &systems) { systems.add(stok::Stage::PostSimulation, "regen", [](stok::World &w, const stok::StageContext &c) { ... }); }
//   STOK_DEFINE_GAME_MODULE("mygame", registerTypes, registerSystems, nullptr)
//
// The project file names it: "settings": { "gameModule": "mygame" } -> mygame.dll next to the player / editor executable. The player and the
// editor open it at startup, check it against the engine (below), then call registerTypes and registerSystems. A module that does not match
// is refused with a message and the program carries on without it. Rules for modules: the same compiler and dynamic C++ runtime as the engine
// (a debug module does not load into a release engine), only public headers, no raw engine pointers kept across frames (use handles).

namespace stok {

// Bumped when GameModuleApi or the meaning of its functions changes.
inline constexpr uint32_t GAME_MODULE_API_VERSION = 1;

// What kind of binary this is, as far as mixing with the engine matters: debug and release runtimes, and AddressSanitizer, have different STL
// layouts and heaps. Computed in the header, so a module records how IT was built.
#if defined(__SANITIZE_ADDRESS__)
#define STOK_MODULE_ASAN_SUFFIX "+asan"
#else
#define STOK_MODULE_ASAN_SUFFIX ""
#endif
#if defined(_DEBUG)
#define STOK_MODULE_BUILD_CONFIG "debug" STOK_MODULE_ASAN_SUFFIX
#else
#define STOK_MODULE_BUILD_CONFIG "release" STOK_MODULE_ASAN_SUFFIX
#endif

#ifndef STOK_ENGINE_VERSION
#error "STOK_ENGINE_VERSION is defined by CMake for every target that links stok::engine"
#endif

// Registers systems of one module, so they are named after it ("mygame.regen") and can be found again (hot reload, Task 8.3).
class STOK_API SystemRegistrar {
  public:
    SystemRegistrar(World &world, std::string moduleName);

    // Like World::addSystem; the name is prefixed with the module's. False (and nothing added) for a duplicate name.
    bool add(Stage stage, std::string_view name, SystemFunction function);

    World &world() const { return world_; }
    const std::string &moduleName() const { return moduleName_; }
    const std::vector<std::pair<Stage, std::string>> &added() const { return added_; } // stage and full name
    size_t refused() const { return refused_; }                                      // add() calls that were refused

  private:
    World &world_;
    std::string moduleName_;
    std::vector<std::pair<Stage, std::string>> added_;
    size_t refused_ = 0;
};

// The table a module hands to the engine. Plain function pointers and C strings only: it is read before anything else is trusted.
struct GameModuleApi {
    uint32_t structSize;               // sizeof(GameModuleApi) as the module was built (the engine refuses a smaller one)
    uint32_t apiVersion;               // GAME_MODULE_API_VERSION the module was built with
    const char *name;                  // "fps_game": prefix of the module's systems
    const char *engineVersion;         // STOK_ENGINE_VERSION the module was built against
    const char *buildConfig;           // STOK_MODULE_BUILD_CONFIG
    void (*registerTypes)(TypeRegistry &);   // components and other reflected types; may be null
    void (*registerSystems)(SystemRegistrar &); // systems into the stage schedule; may be null
    void (*onShutdown)();              // before the program (or, with hot reload, the library) goes away; may be null
};

#define STOK_GAME_MODULE_ENTRY_NAME "stokGetGameModule"

#if defined(_WIN32)
#define STOK_GAME_MODULE_EXPORT extern "C" __declspec(dllexport)
#else
#define STOK_GAME_MODULE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// Defines the one exported entry point of a module. Use exactly once in a module's .cpp.
#define STOK_DEFINE_GAME_MODULE(NAME, REGISTER_TYPES, REGISTER_SYSTEMS, ON_SHUTDOWN)                                                        \
    STOK_GAME_MODULE_EXPORT const ::stok::GameModuleApi *stokGetGameModule() {                                                              \
        static const ::stok::GameModuleApi api{sizeof(::stok::GameModuleApi), ::stok::GAME_MODULE_API_VERSION, NAME, STOK_ENGINE_VERSION,   \
                                               STOK_MODULE_BUILD_CONFIG, REGISTER_TYPES, REGISTER_SYSTEMS, ON_SHUTDOWN};                    \
        return &api;                                                                                                                         \
    }

// Engine side -------------------------------------------------------------------------------------------------------------------------

// The build flavour the ENGINE was built as (what a module's `buildConfig` must equal).
STOK_API const char *engineBuildConfig();

// Checks a module's table against this engine: the struct is big enough, the API version is the engine's, the engine versions are compatible
// (while 0.x: major.minor equal, as for projects), the build configs are equal, a name is given. False and a message that says what differs.
STOK_API bool validateGameModuleApi(const GameModuleApi &api, std::string *error);

// One opened module. open() loads the library and validates it; nothing is registered until registerTypes / registerSystems.
class STOK_API GameModule {
  public:
    ~GameModule();
    GameModule(const GameModule &) = delete;
    GameModule &operator=(const GameModule &) = delete;

    // nullptr and a message (naming the file) if the library cannot be loaded, has no entry point, or does not match the engine.
    static std::unique_ptr<GameModule> open(const std::filesystem::path &file, std::string *error);

    const std::string &name() const { return name_; }
    const std::filesystem::path &path() const { return library_.path(); }
    const GameModuleApi &api() const { return *api_; }

    // Calls the module's registration. registerTypes is false (with a message) when the registry refused something the module added.
    bool registerTypes(TypeRegistry &types, std::string *error);
    // Adds the module's systems to `world` (before the first tick). False when a system name was refused.
    bool registerSystems(World &world, std::string *error);

    size_t componentCount() const { return componentCount_; }
    size_t systemCount() const { return systems_.size(); }
    const std::vector<std::pair<Stage, std::string>> &systems() const { return systems_; }

    // Calls onShutdown once. Destroying a GameModule never unloads the library (systems and component functions in the World still point into
    // it): it stays in the process until exit. Hot reload (GameModuleHost, Task 8.3) calls teardown() first.
    void shutdown();

    // Hot reload (Task 8.3): removes everything this module put into `world` and `types` (its systems; its components' pools in the world's
    // registry, so every instance, and their reflection entries), calls onShutdown and unloads the library. After this the object is empty.
    // The caller has stored what it wants to keep (component values) and must not hold pointers into the module (ComponentInfo, functions).
    void teardown(World &world, TypeRegistry &types);
    const std::vector<std::string> &componentNames() const { return componentNames_; }

    void publishStats(FrameStats &out) const; // game.module.loaded, .components, .systems

  private:
    GameModule() = default;

    DynamicLibrary library_;
    const GameModuleApi *api_ = nullptr;
    std::string name_;
    size_t componentCount_ = 0;
    std::vector<std::string> componentNames_;
    std::vector<std::string> structNames_; // data structs (Task 8.4)
    std::vector<std::pair<Stage, std::string>> systems_;
    bool shutDown_ = false;
};

// The module a project asks for: settings.gameModule "fps_game" -> <directory>/fps_game.dll (.so), searched in `directories` in order (the
// executable's folder first). Empty path if the project names none; the first directory's candidate (which will fail to open, with a message
// naming it) if none of them has the file.
STOK_API std::filesystem::path findGameModuleFile(const Project &project, const std::vector<std::filesystem::path> &directories);

// Opens the project's module from a private copy and replaces it while the program runs (Task 8.3, decision 062). The copy (module and, if
// there is one, its .pdb, in a folder of its own per load under `shadowRoot`) is what gets loaded, so the build can overwrite the original at
// any time and a debugger holds the copy's .pdb, not the build's. Reload keeps the entities: the values of the module's components are read
// through reflection, the old library is torn down and unloaded, the new one registers and the values are written back (fields that no longer
// exist are dropped, new ones keep their defaults). A reload that fails at any step leaves the old module in place (or puts it back).
// Everything is on the calling thread, between frames (not while a stage runs). Module-side requirements: no engine pointers kept across
// frames, and handlers a module subscribed to the event bus must be removed in onShutdown.
class STOK_API GameModuleHost {
  public:
    GameModuleHost(std::filesystem::path file, std::filesystem::path shadowRoot);
    ~GameModuleHost();
    GameModuleHost(const GameModuleHost &) = delete;
    GameModuleHost &operator=(const GameModuleHost &) = delete;

    // First load: copy, open, validate, registerTypes, registerSystems. False and a message if any step fails (nothing stays registered).
    bool load(TypeRegistry &types, World &world, std::string *error);

    // True when the module file differs from the loaded one (size or time) and has not changed for one poll interval (a build writes it in
    // pieces). Cheap: one stat per interval. A file that failed to reload is not tried again until it changes.
    bool changed();
    // Replaces the loaded module by the file's current version, keeping the values of its components. False and a message if that failed;
    // the previous module is then still (or again) loaded and working.
    bool reload(TypeRegistry &types, World &world, std::string *error);
    // changed() then reload(). True if a reload happened.
    bool poll(TypeRegistry &types, World &world);

    GameModule *module() { return module_.get(); }
    const std::filesystem::path &file() const { return file_; }
    void publishStats(FrameStats &out) const; // game.module.reloads, .reload_failures, .last_reload_us

  private:
    struct Signature {
        uint64_t size = 0;
        int64_t time = 0;
        bool exists = false;
        bool operator==(const Signature &other) const = default;
    };
    Signature signatureOf() const;
    std::filesystem::path makeShadow(std::string *error);

    std::filesystem::path file_;
    std::filesystem::path shadowRoot_;
    std::unique_ptr<GameModule> module_;
    std::filesystem::path shadowFile_; // the copy that is loaded
    Signature loaded_;                 // of file_, when the loaded copy was made
    Signature seen_;                   // at the last poll
    Signature failed_;                 // the version that failed to reload
    bool failedValid_ = false;
    int64_t nextPollNanoseconds_ = 0;
    int serial_ = 0;
    int64_t reloads_ = 0;
    int64_t failures_ = 0;
    double lastReloadMs_ = 0.0;
};

// game.hot_reload (watch the module file and reload it while the program runs; read at startup) and the test aid game.exit_after_reloads.
STOK_API void registerGameCVars(CVarRegistry &registry);

// Counters over the whole run: game.module.opened, game.module.refused.
STOK_API void publishGameModuleStats(FrameStats &out);

} // namespace stok
