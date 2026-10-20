#pragma once

#include "stok/core/export.hpp"
#include "stok/platform/input.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A scripted input file for headless runs and tests (`player --input-script file.json`): input events that
// happen at given rendered frames, replacing the real devices. Format, version 1:
//
//   { "version": 1,
//     "events": [
//       { "frame": 0, "type": "key_down",   "key": "W" },
//       { "frame": 3, "type": "key_up",     "key": "W" },
//       { "frame": 4, "type": "mouse_move", "dx": 5, "dy": -2 },          // optional "x", "y": pointer position
//       { "frame": 4, "type": "mouse_wheel","dx": 0, "dy": 1 },
//       { "frame": 5, "type": "mouse_down", "button": "Left" },           // Left Middle Right X1 X2
//       { "frame": 6, "type": "mouse_up",   "button": "Left" },
//       { "frame": 0, "type": "gamepad_connected", "pad": 0 },
//       { "frame": 1, "type": "gamepad_axis", "pad": 0, "axis": "LeftX", "value": 0.75 },
//       { "frame": 2, "type": "gamepad_down", "pad": 0, "button": "South" },
//       { "frame": 9, "type": "focus_lost" }
//     ] }
//
// Key, button and axis names are those of stok/platform/input.hpp (case-insensitive). Sticks are -1..1 with
// right and UP positive, triggers 0..1. Events of the same frame are applied in file order, before that
// frame's fixed ticks run. A file with an unknown name, a bad field or a negative frame is rejected as a
// whole, with the index of the offending event.

namespace stok {

struct ScriptedEvent {
    int64_t frame = 0;
    InputEvent event;
};

class STOK_API InputScript {
  public:
    // Returns nullopt and fills `error` (which names the file) if the file is missing or invalid.
    static std::optional<InputScript> load(const std::filesystem::path &path, std::string *error);
    static std::optional<InputScript> parse(std::string_view json, std::string_view sourceName, std::string *error);

    size_t eventCount() const { return events_.size(); }
    int64_t lastFrame() const { return events_.empty() ? -1 : events_.back().frame; } // -1 for an empty script
    const std::vector<ScriptedEvent> &events() const { return events_; }              // sorted by frame, stable
    // The events scheduled for exactly `frame`, in file order.
    std::span<const ScriptedEvent> eventsFor(int64_t frame) const;

  private:
    std::vector<ScriptedEvent> events_;
};

} // namespace stok
