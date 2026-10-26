#pragma once

#include "stok/core/export.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

// Console variables (cvars): named, typed settings that can change at runtime.
//
//   static auto vsync = stok::CVarRegistry::global().add("r.vsync", true, "Wait for vertical sync",
//                                                        stok::CVAR_SAVED);
//   if (vsync.get()) { ... }          // lock-free for bool/int/float, from any thread
//   vsync.set(false);                  // runtime change
//
// A value comes from the highest layer that has one (lowest to highest):
//   code default < Engine config < Project config < User config < Runtime (console, --set).
// Config files are plain text, one `name = value` per line, `#` starts a comment, strings may be
// quoted ("..." with \\ \" \n \t escapes):
//   r.vsync = false
//   log.level = "debug"      # trailing comment
// Names are lowercase, dot-separated: r.vsync, input.mouse_sensitivity.

namespace stok {

enum class CVarType { Bool, Int, Float, String };
STOK_API const char *cvarTypeName(CVarType type); // "bool", "int", "float", "string"

enum CVarFlags : uint32_t {
    CVAR_NONE = 0,
    CVAR_SAVED = 1u << 0,     // written to the user config by saveFile()
    CVAR_READ_ONLY = 1u << 1, // config files may set it, runtime changes are rejected
};

// Lowest to highest priority. Preset (Task 11.0) holds the values of the quality preset (stok/render/quality.hpp), so every config file wins.
enum class CVarLayer : int { Preset, Engine, Project, User, Runtime };
inline constexpr int CVAR_LAYER_COUNT = 5;
STOK_API const char *cvarLayerName(CVarLayer layer);

using CVarValue = std::variant<bool, int64_t, double, std::string>;
STOK_API CVarValue cvarDefaultOfType(CVarType type);
// The value as it is written in a config file (strings quoted).
STOK_API std::string cvarValueToText(const CVarValue &value);

// Returns an empty string if the value is acceptable, otherwise the reason it is not.
using CVarValidator = std::function<std::string(const CVarValue &value)>;

namespace detail {

struct CVarEntry {
    std::string name;
    std::string description;
    CVarType type = CVarType::Bool;
    uint32_t flags = CVAR_NONE;

    // current value, readable from any thread without the registry lock
    std::atomic<int64_t> integer{0}; // bool is stored as 0/1
    std::atomic<double> real{0.0};
    mutable std::mutex textMutex;
    std::string text;

    // guarded by the registry mutex
    CVarValue defaultValue;
    std::optional<CVarValue> layers[CVAR_LAYER_COUNT];
    CVarValidator validator;
    std::vector<std::function<void(const CVarValue &)>> callbacks;
};

template <typename T>
inline constexpr bool IS_CVAR_TYPE =
    std::is_same_v<T, bool> || std::is_same_v<T, int64_t> || std::is_same_v<T, double> ||
    std::is_same_v<T, std::string>;

template <typename T>
constexpr CVarType cvarTypeOf() {
    if constexpr (std::is_same_v<T, bool>) {
        return CVarType::Bool;
    } else if constexpr (std::is_same_v<T, int64_t>) {
        return CVarType::Int;
    } else if constexpr (std::is_same_v<T, double>) {
        return CVarType::Float;
    } else {
        return CVarType::String;
    }
}

} // namespace detail

class CVarRegistry;

// Typed handle to a registered cvar; cheap to copy. A default-constructed handle is invalid
// (valid() == false), which is what add() returns after a registration error.
template <typename T>
class CVar {
    static_assert(detail::IS_CVAR_TYPE<T>, "cvars are bool, int64_t, double or std::string");

  public:
    CVar() = default;

    bool valid() const { return entry_ != nullptr; }
    const std::string &name() const { return entry_->name; }

    T get() const {
        if constexpr (std::is_same_v<T, bool>) {
            return entry_->integer.load(std::memory_order_relaxed) != 0;
        } else if constexpr (std::is_same_v<T, int64_t>) {
            return entry_->integer.load(std::memory_order_relaxed);
        } else if constexpr (std::is_same_v<T, double>) {
            return entry_->real.load(std::memory_order_relaxed);
        } else {
            std::lock_guard lock(entry_->textMutex);
            return entry_->text;
        }
    }

    // Runtime layer. Returns false (and fills `error`) for read-only cvars or rejected values.
    inline bool set(const T &value, std::string *error = nullptr) const;
    // Called after the effective value changed, from the thread that changed it.
    inline void onChange(std::function<void(const T &)> callback) const;

  private:
    friend class CVarRegistry;
    CVar(CVarRegistry *registry, detail::CVarEntry *entry) : registry_(registry), entry_(entry) {}

    CVarRegistry *registry_ = nullptr;
    detail::CVarEntry *entry_ = nullptr;
};

struct CVarLoadResult {
    size_t applied = 0;             // lines that set a value
    std::vector<std::string> errors; // "source:line: message", loading continues after an error
    bool opened = true;             // false if a file could not be opened
};

struct CVarInfo {
    std::string name;
    std::string description;
    CVarType type;
    uint32_t flags;
    CVarValue value;                  // effective value
    CVarValue defaultValue;
    std::optional<CVarLayer> layer;   // layer providing `value`; nullopt = the code default
};

// All functions are thread-safe. Change callbacks run after the registry lock is released, so a
// callback may read and set other cvars.
class STOK_API CVarRegistry {
  public:
    CVarRegistry();
    ~CVarRegistry();
    CVarRegistry(const CVarRegistry &) = delete;
    CVarRegistry &operator=(const CVarRegistry &) = delete;

    static CVarRegistry &global(); // the registry the engine and games use

    // Registers a cvar. An invalid or duplicate name is a programmer error (STOK_VERIFY); the
    // returned handle is then invalid, or the existing one if the duplicate has the same type.
    template <typename T>
    CVar<T> add(std::string_view name, T defaultValue, std::string_view description,
                uint32_t flags = CVAR_NONE, CVarValidator validator = {}) {
        static_assert(detail::IS_CVAR_TYPE<T>, "cvars are bool, int64_t, double or std::string");
        detail::CVarEntry *entry = registerEntry(name, detail::cvarTypeOf<T>(), CVarValue(std::move(defaultValue)),
                                                 description, flags, std::move(validator));
        return CVar<T>(this, entry);
    }

    bool exists(std::string_view name) const;
    std::optional<CVarInfo> info(std::string_view name) const;
    std::vector<CVarInfo> list() const; // sorted by name

    // Text is parsed according to the cvar's type: bool (true/false/1/0/on/off/yes/no), int,
    // float, or any string. Layers other than Runtime may set read-only cvars.
    bool setFromString(std::string_view name, std::string_view text, CVarLayer layer, std::string *error);
    // The type of `value` must match the cvar's type exactly.
    bool setValue(std::string_view name, CVarValue value, CVarLayer layer, std::string *error);
    // Removes every value of one layer (before reloading its file).
    void clearLayer(CVarLayer layer);

    // Config text/file, see the top of this header. Does not clear the layer first. Errors (unknown
    // name, wrong type, bad syntax) are collected with their `source:line` and do not stop loading.
    CVarLoadResult loadText(std::string_view text, std::string_view sourceName, CVarLayer layer);
    CVarLoadResult loadFile(const std::filesystem::path &path, CVarLayer layer);

    // Writes the CVAR_SAVED cvars whose effective value differs from what the layers below User
    // would give (so the file only contains what the user changed).
    std::string saveText() const;
    bool saveFile(const std::filesystem::path &path, std::string *error) const;

    // Calls `callback` whenever the effective value of an existing cvar changes (see CVar::onChange for
    // the typed form). Returns false if there is no such cvar.
    bool onChange(std::string_view name, std::function<void(const CVarValue &)> callback);

    // Low-level; use add().
    detail::CVarEntry *registerEntry(std::string_view name, CVarType type, CVarValue defaultValue,
                                     std::string_view description, uint32_t flags, CVarValidator validator);
    void addChangeCallback(detail::CVarEntry *entry, std::function<void(const CVarValue &)> callback);

  private:
    struct Pending; // callbacks to run after unlocking
    detail::CVarEntry *find(std::string_view name) const;
    bool setLocked(detail::CVarEntry &entry, CVarValue value, CVarLayer layer, std::string *error,
                   std::vector<Pending> &pending);

    mutable std::mutex mutex_;
    std::map<std::string, std::unique_ptr<detail::CVarEntry>, std::less<>> entries_;
};

template <typename T>
bool CVar<T>::set(const T &value, std::string *error) const {
    return registry_->setValue(entry_->name, CVarValue(value), CVarLayer::Runtime, error);
}

template <typename T>
void CVar<T>::onChange(std::function<void(const T &)> callback) const {
    registry_->addChangeCallback(entry_, [callback = std::move(callback)](const CVarValue &value) {
        callback(std::get<T>(value));
    });
}

// Registers the engine's own cvars in `registry` (safe to call more than once):
//   log.level (string, saved): minimum level of every log category; see stok/core/log.hpp
//   mem.frame_arena_kib (int, read-only): size of the per-frame arena; see stok/core/memory.hpp
//   jobs.single_threaded (bool): run all jobs inline; jobs.threads (int, read-only): see stok/core/jobs.hpp
//   sim.tick_rate, sim.max_frame_time_ms (int, read-only): see stok/core/frame_clock.hpp
//   app.background_sleep_ms, app.frame_sleep_ms (int): main loop pacing, see the player (Task 1.7)
//   input.gamepad_deadzone, input.trigger_deadzone (float, saved): see stok/platform/input.hpp
STOK_API void registerCoreCVars(CVarRegistry &registry);

} // namespace stok
