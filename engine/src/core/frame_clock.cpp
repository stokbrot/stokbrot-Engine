#include "stok/core/frame_clock.hpp"

#include "stok/core/assert.hpp"

#include <algorithm>

namespace stok {

namespace {
constexpr int64_t NANOSECONDS_PER_SECOND = 1'000'000'000;
constexpr int MIN_TICK_RATE = 1;
constexpr int MAX_TICK_RATE = 1000;
} // namespace

FrameClock::FrameClock(FrameClockConfig config) : tickRate_(config.tickRate), maxFrameNanoseconds_(config.maxFrameNanoseconds) {
    const bool validRate = tickRate_ >= MIN_TICK_RATE && tickRate_ <= MAX_TICK_RATE;
    STOK_VERIFY(validRate, "FrameClock tick rate must be between {} and {}, got {}", MIN_TICK_RATE, MAX_TICK_RATE, tickRate_);
    tickRate_ = std::clamp(tickRate_, MIN_TICK_RATE, MAX_TICK_RATE);

    const bool validMax = maxFrameNanoseconds_ > 0;
    STOK_VERIFY(validMax, "FrameClock maximum frame time must be positive, got {} ns", maxFrameNanoseconds_);
    if (!validMax) {
        maxFrameNanoseconds_ = FrameClockConfig{}.maxFrameNanoseconds;
    }
}

FrameStep FrameClock::advance(int64_t rawDeltaNanoseconds) {
    FrameStep step;
    step.rawNanoseconds = rawDeltaNanoseconds;

    int64_t delta = std::max<int64_t>(rawDeltaNanoseconds, 0);
    step.clamped = delta > maxFrameNanoseconds_;
    delta = std::min(delta, maxFrameNanoseconds_);
    step.deltaNanoseconds = delta;

    // time x rate: one tick is exactly NANOSECONDS_PER_SECOND of it, whatever the rate, so no rounding is involved
    accumulator_ += delta * tickRate_;
    step.ticks = static_cast<int>(accumulator_ / NANOSECONDS_PER_SECOND);
    accumulator_ %= NANOSECONDS_PER_SECOND;
    step.alpha = alpha();

    ++totals_.frames;
    totals_.ticks += step.ticks;
    totals_.clampedFrames += step.clamped ? 1 : 0;
    totals_.simulatedNanoseconds += delta;

    fpsWindowNanoseconds_ += std::max<int64_t>(rawDeltaNanoseconds, 0);
    ++fpsWindowFrames_;
    if (fpsWindowNanoseconds_ >= NANOSECONDS_PER_SECOND) {
        fps_ = static_cast<double>(fpsWindowFrames_) * static_cast<double>(NANOSECONDS_PER_SECOND) /
               static_cast<double>(fpsWindowNanoseconds_);
        fpsWindowNanoseconds_ = 0;
        fpsWindowFrames_ = 0;
    }
    return step;
}

double FrameClock::alpha() const {
    return static_cast<double>(accumulator_) / static_cast<double>(NANOSECONDS_PER_SECOND);
}

} // namespace stok
