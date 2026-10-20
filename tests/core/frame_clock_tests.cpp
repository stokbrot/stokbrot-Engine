#include "stok/core/assert.hpp"
#include "stok/core/frame_clock.hpp"
#include "stok/core/log.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace {

using stok::FrameClock;
using stok::FrameClockConfig;
using stok::FrameStep;

constexpr int64_t SECOND = 1'000'000'000;
constexpr int64_t MS = 1'000'000;

// What the clock must produce: floor(simulated seconds x tick rate), in exact integer arithmetic.
constexpr int64_t expectedTicks(int64_t simulatedNanoseconds, int tickRate) { return simulatedNanoseconds * tickRate / SECOND; }

std::vector<std::string> g_failures;
void recordFailure(const stok::AssertFailure &failure) { g_failures.push_back(failure.message); }

struct FailureCapture {
    stok::AssertHandler previous;
    FailureCapture() {
        g_failures.clear();
        stok::logSetConsoleEnabled(false);
        previous = stok::setAssertHandler(recordFailure);
    }
    ~FailureCapture() {
        stok::setAssertHandler(previous);
        stok::logSetConsoleEnabled(true);
    }
};

} // namespace

TEST_CASE("FrameClock: N frames at a fixed frame time produce exactly the expected number of ticks") {
    struct Case {
        int rate;
        int64_t dt;
        int frames;
        int64_t expected;
    };
    const Case cases[] = {
        {60, 16'666'667, 600, 600},   // 1/60 s rounded to the nearest nanosecond: 600 frames = 600 ticks
        {60, 20'000'000, 100, 120},   // 50 fps against a 60 Hz simulation: some frames run two ticks
        {60, 8'333'333, 1000, 499},   // 120 fps: 1000 x 8,333,333 ns is 8.333 s, which holds only 499.98 ticks
        {100, 10'000'000, 1000, 1000},
        {100, 5'000'000, 1001, 500},  // every second frame runs a tick
        {30, 33'333'333, 90, 89},     // 90 x 33,333,333 ns is just under 3 s: 89 ticks, not 90
        {144, 7'000'000, 1000, 1008},
        {1, 250'000'000, 12, 3},
    };
    for (const auto &c : cases) {
        CAPTURE(c.rate);
        CAPTURE(c.dt);
        CAPTURE(c.frames);
        FrameClock clock({.tickRate = c.rate});
        int64_t ticks = 0;
        for (int i = 0; i < c.frames; ++i) {
            ticks += clock.advance(c.dt).ticks;
        }
        CHECK(ticks == c.expected);
        CHECK(ticks == expectedTicks(c.dt * c.frames, c.rate)); // and that is just the formula
        CHECK(clock.totals().ticks == ticks);
        CHECK(clock.totals().frames == c.frames);
        CHECK(clock.totals().clampedFrames == 0);
    }
}

TEST_CASE("FrameClock: a frame time one nanosecond short of 1/60 s loses a tick over 600 frames (documented rounding)") {
    // 16,666,666 ns x 600 = 9.9999996 s: the 600th tick is not yet due. This is not a bug: the caller
    // chooses the frame time, and a deterministic run should use 16,666,667 (the rounded value).
    FrameClock clock({.tickRate = 60});
    int64_t ticks = 0;
    for (int i = 0; i < 600; ++i) {
        ticks += clock.advance(16'666'666).ticks;
    }
    CHECK(ticks == 599);
    CHECK(clock.alpha() > 0.99);
}

TEST_CASE("FrameClock: there is no drift over a million frames") {
    FrameClock clock({.tickRate = 60});
    for (int i = 0; i < 1'000'000; ++i) {
        clock.advance(16'666'667);
    }
    const int64_t simulated = 1'000'000LL * 16'666'667;
    CHECK(clock.totals().simulatedNanoseconds == simulated);
    CHECK(clock.totals().ticks == expectedTicks(simulated, 60)); // exact, not "close"
    CHECK(clock.totals().ticks == 1'000'000);
}

TEST_CASE("FrameClock: random frame times, ticks are always floor(simulated time x rate) and alpha stays between 0 and 1") {
    std::mt19937_64 random(7);
    for (const int rate : {1, 24, 60, 144, 1000}) {
        CAPTURE(rate);
        FrameClock clock({.tickRate = rate});
        int64_t simulated = 0;
        int64_t ticks = 0;
        for (int frame = 0; frame < 20'000; ++frame) {
            // frame times from 0 to 100 ms, with an occasional long hitch up to 2 s (clamped to 250 ms)
            const int64_t raw = (random() % 50 == 0) ? static_cast<int64_t>(random() % (2 * SECOND)) : static_cast<int64_t>(random() % (100 * MS));
            const FrameStep step = clock.advance(raw);
            simulated += step.deltaNanoseconds;
            ticks += step.ticks;
            REQUIRE(step.alpha >= 0.0);
            REQUIRE(step.alpha < 1.0);
            REQUIRE(step.deltaNanoseconds == std::min<int64_t>(raw, 250 * MS));
            REQUIRE(step.clamped == (raw > 250 * MS));
            REQUIRE(ticks == expectedTicks(simulated, rate));
            // ticks + alpha is the simulated time in tick units; it must match the exact value
            REQUIRE(std::abs((static_cast<double>(ticks) + step.alpha) - static_cast<double>(simulated) * rate / 1e9) < 1e-6);
        }
        CHECK(clock.totals().simulatedNanoseconds == simulated);
    }
}

TEST_CASE("FrameClock: the tick count over a duration does not depend on how the frames are cut up") {
    // 10 simulated seconds as 1 ms frames, as 7 ms frames + remainder, and as one hundred 100 ms frames
    auto runWith = [](int64_t frameTime) {
        FrameClock clock({.tickRate = 60});
        int64_t left = 10 * SECOND;
        while (left > 0) {
            clock.advance(std::min(frameTime, left));
            left -= std::min(frameTime, left);
        }
        return clock.totals().ticks;
    };
    CHECK(runWith(1 * MS) == 600);
    CHECK(runWith(7 * MS) == 600);
    CHECK(runWith(100 * MS) == 600);
    CHECK(runWith(250 * MS) == 600);
    CHECK(runWith(3'333'333) == 600);
}

TEST_CASE("FrameClock: alpha is the leftover fraction of a tick") {
    FrameClock clock({.tickRate = 60});
    FrameStep step = clock.advance(8'333'333); // half a tick
    CHECK(step.ticks == 0);
    CHECK(step.alpha == doctest::Approx(0.5).epsilon(1e-6));
    step = clock.advance(8'333'334);           // completes the tick exactly: 16,666,667 ns
    CHECK(step.ticks == 1);
    CHECK(step.alpha < 1e-6);
    CHECK(clock.alpha() == step.alpha);
    step = clock.advance(0);                   // time did not move: nothing changes
    CHECK(step.ticks == 0);
    CHECK(step.alpha == clock.alpha());
}

TEST_CASE("FrameClock: a long hitch is clamped, so there is no spiral of catch-up ticks") {
    FrameClock clock({.tickRate = 60});
    FrameStep step = clock.advance(5 * SECOND); // a debugger break
    CHECK(step.clamped);
    CHECK(step.rawNanoseconds == 5 * SECOND);
    CHECK(step.deltaNanoseconds == 250 * MS);
    CHECK(step.ticks == 15); // 0.25 s x 60, not 300
    CHECK(clock.totals().clampedFrames == 1);
    CHECK(clock.totals().simulatedNanoseconds == 250 * MS);

    step = clock.advance(16'666'667); // and the very next frame is normal again
    CHECK_FALSE(step.clamped);
    CHECK(step.ticks <= 1);

    step = clock.advance(250 * MS); // exactly the maximum is not clamped
    CHECK_FALSE(step.clamped);
    step = clock.advance(250 * MS + 1);
    CHECK(step.clamped);
    CHECK(clock.totals().clampedFrames == 2);
}

TEST_CASE("FrameClock: the maximum frame time is configurable") {
    FrameClock clock({.tickRate = 100, .maxFrameNanoseconds = 50 * MS});
    CHECK(clock.maxFrameNanoseconds() == 50 * MS);
    const FrameStep step = clock.advance(SECOND);
    CHECK(step.clamped);
    CHECK(step.ticks == 5); // 50 ms at 100 Hz
}

TEST_CASE("FrameClock: negative and zero frame times simulate nothing") {
    FrameClock clock({.tickRate = 60});
    clock.advance(8 * MS);
    const double before = clock.alpha();

    FrameStep step = clock.advance(-5 * SECOND); // a clock that went backwards
    CHECK(step.ticks == 0);
    CHECK(step.deltaNanoseconds == 0);
    CHECK_FALSE(step.clamped);
    CHECK(step.rawNanoseconds == -5 * SECOND);
    CHECK(clock.alpha() == before);

    step = clock.advance(0);
    CHECK(step.ticks == 0);
    CHECK(clock.alpha() == before);
    CHECK(clock.totals().frames == 3); // they are still frames
    CHECK(clock.totals().simulatedNanoseconds == 8 * MS);
}

TEST_CASE("FrameClock: a very high tick rate cannot overflow the accumulator") {
    FrameClock clock({.tickRate = 1000, .maxFrameNanoseconds = 10 * SECOND});
    const FrameStep step = clock.advance(10 * SECOND);
    CHECK(step.ticks == 10'000);
    CHECK(clock.totals().ticks == 10'000);
}

TEST_CASE("FrameClock: tickSeconds matches the rate") {
    CHECK(FrameClock({.tickRate = 60}).tickSeconds() == doctest::Approx(1.0 / 60.0));
    CHECK(FrameClock({.tickRate = 1}).tickSeconds() == 1.0);
    CHECK(FrameClock({.tickRate = 1000}).tickRate() == 1000);
}

TEST_CASE("FrameClock: an invalid configuration is reported and replaced by the nearest valid value") {
    FailureCapture capture;
    CHECK(FrameClock({.tickRate = 0}).tickRate() == 1);
    CHECK(FrameClock({.tickRate = -60}).tickRate() == 1);
    CHECK(FrameClock({.tickRate = 5000}).tickRate() == 1000);
    CHECK(g_failures.size() == 3);

    g_failures.clear();
    FrameClock noMax({.tickRate = 60, .maxFrameNanoseconds = 0});
    CHECK(g_failures.size() == 1);
    CHECK(noMax.maxFrameNanoseconds() == 250 * MS);
    CHECK(noMax.advance(SECOND).ticks == 15);

    g_failures.clear();
    FrameClock fine({.tickRate = 1000});
    FrameClock alsoFine({.tickRate = 1});
    CHECK(g_failures.empty()); // the limits themselves are valid
}

TEST_CASE("FrameClock: frames per second is measured over real time, not simulated time") {
    FrameClock clock({.tickRate = 60});
    CHECK(clock.framesPerSecond() == 0.0);
    for (int i = 0; i < 999; ++i) {
        clock.advance(MS);
    }
    CHECK(clock.framesPerSecond() == 0.0); // not a full second yet
    clock.advance(MS);
    CHECK(clock.framesPerSecond() == doctest::Approx(1000.0));

    // 100 fps with frames of 10 ms; a hitch frame counts with its real length even though it is clamped
    FrameClock slow({.tickRate = 60});
    for (int i = 0; i < 4; ++i) {
        slow.advance(MS * 250); // 1 s in 4 frames
    }
    CHECK(slow.framesPerSecond() == doctest::Approx(4.0));
    FrameClock hitch({.tickRate = 60});
    hitch.advance(2 * SECOND); // one frame took 2 s (clamped for the simulation)
    CHECK(hitch.framesPerSecond() == doctest::Approx(0.5));
}

TEST_CASE("FrameClock: total statistics add up") {
    FrameClock clock({.tickRate = 60});
    int64_t ticks = 0;
    int clamped = 0;
    for (int i = 0; i < 100; ++i) {
        const FrameStep step = clock.advance(i % 10 == 0 ? SECOND : 16 * MS);
        ticks += step.ticks;
        clamped += step.clamped ? 1 : 0;
    }
    CHECK(clock.totals().frames == 100);
    CHECK(clock.totals().ticks == ticks);
    CHECK(clock.totals().clampedFrames == clamped);
    CHECK(clamped == 10);
    CHECK(clock.totals().simulatedNanoseconds == 10 * 250 * MS + 90 * 16 * MS);
}
