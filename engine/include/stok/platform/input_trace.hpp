#pragma once

#include "stok/core/export.hpp"
#include "stok/platform/input.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Records what the input state looked like in every rendered frame, as JSON, so a headless run can be
// checked without looking at anything (`player --input-trace out.json`). Per frame:
//   { "frame": 3,
//     "keysDown": ["W"], "keysPressed": ["W"], "keysReleased": [],
//     "mouse": { "down": [], "pressed": [], "released": [], "dx": 5, "dy": -2, "wheelX": 0, "wheelY": 0, "x": 0, "y": 0 },
//     "gamepads": [ { "pad": 0, "down": [], "pressed": [], "released": [], "leftStick": [x, y], "rightStick": [x, y],
//                     "leftTrigger": 0, "rightTrigger": 0 } ],        // connected pads only
//     "ticks": [ { "keysPressed": [], "keysReleased": [], "mousePressed": [], "mouseReleased": [],
//                  "gamepads": [ { "pad": 0, "pressed": [], "released": [] } ] } ] }   // one entry per tick of the frame
// "down" and the stick values are the state while the frame's ticks and drawing ran; "pressed"/"released" are
// the edges of the frame; each entry of "ticks" holds the edges that tick consumed (see InputState).

namespace stok {

class STOK_API InputTrace {
  public:
    static constexpr size_t DEFAULT_MAX_FRAMES = 200'000;

    // A trace of a very long run is cut off after `maxFrames` frames (truncated() then says so).
    explicit InputTrace(size_t maxFrames = DEFAULT_MAX_FRAMES) : maxFrames_(maxFrames) {}

    // Call once per fixed tick of the current frame, with what consumeForTick() returned.
    void recordTick(const TickInput &edges);
    // Call once per rendered frame after its ticks, BEFORE InputState::endFrame().
    void recordFrame(int64_t frame, const InputState &state);

    size_t frameCount() const { return frames_.size(); }
    bool truncated() const { return truncated_; }
    bool writeJson(const std::filesystem::path &path, std::string *error) const;

  private:
    size_t maxFrames_;
    std::vector<TickInput> pendingTicks_;
    // frames are kept as JSON text so this header stays free of the JSON library
    std::vector<std::string> frames_;
    bool truncated_ = false;
};

} // namespace stok
