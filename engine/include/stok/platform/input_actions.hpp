#pragma once

#include "stok/core/export.hpp"
#include "stok/platform/input.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The input ACTION layer: "Jump" instead of "Space". An ActionMap is the loaded config (contexts, actions, bindings);
// an ActionState evaluates it against an InputState, once per rendered frame, and answers per-frame and per-tick queries.
//
// Config format, version 1 (names of keys, buttons and axes are those of stok/platform/input.hpp, case-insensitive):
//
//   { "version": 1,
//     "contexts": [
//       { "name": "gameplay", "priority": 0, "blocking": false, "enabled": true,
//         "actions": [
//           { "name": "Jump", "type": "button",
//             "bindings": [ { "key": "Space" }, { "gamepad": "South" }, { "mouse": "Right" } ] },
//           { "name": "Move", "type": "axis2d",                   // default clamp: length <= 1
//             "bindings": [ { "keys": { "up": "W", "down": "S", "left": "A", "right": "D" } },
//                           { "stick": "Left" } ] },
//           { "name": "Look", "type": "axis2d", "clamp": false,   // mouse motion is not limited to 1
//             "bindings": [ { "mouse": "delta", "scale": 0.003, "invert_y": true }, { "stick": "Right", "scale": 2.0 } ] },
//           { "name": "Zoom", "type": "axis1d",                   // default clamp: -1..1
//             "bindings": [ { "keys": { "negative": "Q", "positive": "E" } }, { "wheel": "y" }, { "trigger": "Right" } ] }
//       ] },
//       { "name": "menu", "priority": 10, "blocking": true, "enabled": false, "actions": [ ... ] } ] }
//
// Binding forms by action type:
//   button:  {"key"}, {"mouse": button}, {"gamepad": button}                (any connected gamepad)
//   axis1d:  {"keys": {negative, positive}}, {"wheel": "x"|"y"}, {"trigger": "Left"|"Right"}, {"axis": gamepad axis},
//            {"mouse": "x"|"y"} (motion since the last endFrame())
//   axis2d:  {"keys": {up, down, left, right}} (any subset), {"stick": "Left"|"Right"}, {"mouse": "delta"}, {"wheel": "both"}
// Every axis binding takes "scale" (default 1) and axis2d bindings take "invert_y". A binding adds to the others of its
// action; the sum is clamped unless the action says "clamp": false.
//
// Contexts: an enabled context evaluates its actions. Contexts are walked from the highest priority down; once an enabled
// BLOCKING context has been evaluated, the lower ones are skipped (their actions read as released and zero), which is how a
// menu takes the keys away from gameplay. Equal priorities keep file order. Action names are unique in the whole map.
// A bad file is rejected as a whole and the error names the file, the context, the action and the binding.

namespace stok {

enum class ActionType : uint8_t { Button, Axis1D, Axis2D };
STOK_API const char *actionTypeName(ActionType type);

// Index into ActionMap::actions(); stable for the life of the map.
using ActionId = int;
inline constexpr ActionId NO_ACTION = -1;

struct ActionBinding {
    enum class Kind : uint8_t { Key, MouseButton, GamepadButton, Keys1D, Keys2D, Wheel, Trigger, GamepadAxis, MouseMotion, Stick };
    Kind kind = Kind::Key;
    Key key = Key::A;
    MouseButton mouseButton = MouseButton::Left;
    GamepadButton gamepadButton = GamepadButton::South;
    GamepadAxis gamepadAxis = GamepadAxis::LeftX; // GamepadAxis, Trigger (LeftTrigger/RightTrigger), Stick (LeftX = left stick, RightX = right)
    std::array<Key, 4> keys{};                    // Keys1D: negative, positive; Keys2D: up, down, left, right
    std::array<bool, 4> keyUsed{};
    int component = 0;                            // Wheel: 0 x, 1 y, 2 both; MouseMotion: 0 x, 1 y, 2 both (delta)
    float scale = 1.0f;
    bool invertY = false;
};

struct ActionDef {
    std::string name;
    ActionType type = ActionType::Button;
    bool clamp = true;
    int context = 0; // index into ActionMap::contexts()
    std::vector<ActionBinding> bindings;
};

struct ContextDef {
    std::string name;
    int priority = 0;
    bool blocking = false;
    bool enabled = true;
    std::vector<ActionId> actions;
};

class STOK_API ActionMap {
  public:
    // Returns nullopt and fills `error` (which names the file) if the file is missing or invalid.
    static std::optional<ActionMap> load(const std::filesystem::path &path, std::string *error);
    static std::optional<ActionMap> parse(std::string_view json, std::string_view sourceName, std::string *error);

    const std::vector<ActionDef> &actions() const { return actions_; }
    const std::vector<ContextDef> &contexts() const { return contexts_; }
    ActionId find(std::string_view action) const; // NO_ACTION if unknown
    int findContext(std::string_view context) const; // -1 if unknown
    // Context indices from the highest priority down (the order they are evaluated in).
    const std::vector<int> &evaluationOrder() const { return order_; }

  private:
    std::vector<ActionDef> actions_;
    std::vector<ContextDef> contexts_;
    std::vector<int> order_;
};

struct ActionStats {
    int64_t updates = 0;          // ActionState::update() calls
    int64_t buttonPresses = 0;    // press edges seen by update()
    int64_t activeBindings = 0;   // bindings that contributed a non-zero value or a held button, summed over all updates
    int64_t blockedActions = 0;   // action evaluations skipped because a blocking context sat above (summed over all updates)
    int64_t contextChanges = 0;   // setContextEnabled() calls that changed something
};

// Evaluates an ActionMap. Holds a pointer to the map: the map must outlive the state.
class STOK_API ActionState {
  public:
    explicit ActionState(const ActionMap &map);

    // Context switches (start with the "enabled" flags of the file). Return false for an unknown name.
    bool setContextEnabled(std::string_view context, bool enabled);
    bool contextEnabled(std::string_view context) const;

    // Once per rendered frame, BEFORE InputState::endFrame().
    void update(const InputState &input);

    // ---- per frame (as of the last update())
    bool down(ActionId action) const;
    bool pressed(ActionId action) const;  // a press edge since the previous endFrame(), also a tap that came and went inside the frame
    bool released(ActionId action) const;
    float value(ActionId action) const;   // Axis1D (and the x of an Axis2D); 1 or 0 for a button
    StickValue vec2(ActionId action) const; // Axis2D; (value, 0) for the others
    // by name; unknown names read as released and zero (and warn once)
    bool down(std::string_view action) const { return down(lookup(action)); }
    bool pressed(std::string_view action) const { return pressed(lookup(action)); }
    bool released(std::string_view action) const { return released(lookup(action)); }
    float value(std::string_view action) const { return value(lookup(action)); }
    StickValue vec2(std::string_view action) const { return vec2(lookup(action)); }

    // ---- per fixed tick: the button edges of the TickInput that InputState::consumeForTick() returned. Respects the contexts
    // enabled now. A press and release inside one tick interval shows both edges (and down() is false).
    bool tickPressed(ActionId action, const TickInput &tick) const;
    bool tickReleased(ActionId action, const TickInput &tick) const;
    bool tickPressed(std::string_view action, const TickInput &tick) const { return tickPressed(lookup(action), tick); }
    bool tickReleased(std::string_view action, const TickInput &tick) const { return tickReleased(lookup(action), tick); }

    const ActionMap &map() const { return *map_; }
    const ActionStats &stats() const { return stats_; }

  private:
    struct Value {
        bool down = false, pressed = false, released = false;
        float x = 0.0f, y = 0.0f;
    };
    ActionId lookup(std::string_view action) const;
    bool actionActive(ActionId action) const; // its context is enabled and not hidden by a blocking one
    void recomputeActive();

    const ActionMap *map_;
    std::vector<Value> values_;
    std::vector<bool> contextEnabled_;
    std::vector<bool> actionActive_;
    mutable bool warnedUnknown_ = false;
    ActionStats stats_;
};

} // namespace stok
