#pragma once

#include "stok/core/export.hpp"

#include <cstdint>

// The two clocks of a game. Simulation (physics, gameplay, scripts) runs in fixed steps, exactly
// `tickRate` per second of simulated time; presentation (rendering, camera, animation blending)
// runs as often as the hardware allows. Every rendered frame does zero, one or several fixed
// ticks, then draws using `alpha`: how far we are between the last two simulation states, in [0, 1).
//
//   FrameClock clock({.tickRate = 60});
//   each frame:  FrameStep step = clock.advance(nanosecondsSinceLastFrame);
//                for (int i = 0; i < step.ticks; ++i) simulate(clock.tickSeconds());
//                render(step.alpha);
//
// The accumulator is an integer (nanoseconds x ticks per second), so over any length of time the
// number of ticks is exactly floor(simulated seconds x tickRate): no floating-point drift, ever.
// A frame longer than maxFrameNanoseconds (a debugger break, a window drag) is clamped, so it
// causes at most tickRate x maxFrame ticks instead of thousands of catch-up steps.

namespace stok {

struct FrameClockConfig {
    int tickRate = 60;                          // simulation ticks per second, 1..1000
    int64_t maxFrameNanoseconds = 250'000'000;  // longest frame time that is simulated (250 ms)
};

struct FrameStep {
    int ticks = 0;                   // fixed simulation steps to run this frame
    double alpha = 0.0;              // interpolation factor in [0, 1) for drawing
    int64_t deltaNanoseconds = 0;    // frame time that was simulated (after clamping)
    int64_t rawNanoseconds = 0;      // frame time as measured
    bool clamped = false;            // rawNanoseconds was longer than the maximum
};

class STOK_API FrameClock {
  public:
    struct Totals {
        int64_t frames = 0;
        int64_t ticks = 0;
        int64_t clampedFrames = 0;
        int64_t simulatedNanoseconds = 0; // sum of the clamped frame times
    };

    // An invalid tick rate or maximum is a STOK_VERIFY failure and is replaced by the nearest valid value.
    explicit FrameClock(FrameClockConfig config = {});

    // `rawDeltaNanoseconds` is the time since the previous frame; a negative value counts as zero.
    FrameStep advance(int64_t rawDeltaNanoseconds);

    int tickRate() const { return tickRate_; }
    double tickSeconds() const { return 1.0 / tickRate_; }
    int64_t maxFrameNanoseconds() const { return maxFrameNanoseconds_; }
    double alpha() const;                 // alpha of the most recent frame
    const Totals &totals() const { return totals_; }
    // Frames per second of real (unclamped) time, averaged over the last full second; 0 until one has passed.
    double framesPerSecond() const { return fps_; }

  private:
    int tickRate_;
    int64_t maxFrameNanoseconds_;
    int64_t accumulator_ = 0; // nanoseconds x ticks per second; one tick = NANOSECONDS_PER_SECOND of it
    Totals totals_;
    int64_t fpsWindowNanoseconds_ = 0;
    int64_t fpsWindowFrames_ = 0;
    double fps_ = 0.0;
};

} // namespace stok
