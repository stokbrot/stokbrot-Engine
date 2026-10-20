#include "stok/core/assert.hpp"
#include "stok/core/log.hpp"
#include "stok/core/memory.hpp"

#include "support/alloc_counter.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <cstdint>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using stok::FrameArena;
using stok::MemoryTag;
using stok::ObjectPool;
using stok::PoolAllocator;
using stok::test::AllocationScope;

// Records assertion failures instead of aborting.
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

bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

bool aligned(const void *pointer, size_t alignment) { return reinterpret_cast<uintptr_t>(pointer) % alignment == 0; }

// the tag statistics are global, so tests compare against what they saw before
struct TagBaseline {
    MemoryTag tag;
    stok::MemoryTagStats before;
    explicit TagBaseline(MemoryTag t) : tag(t), before(stok::memoryStats(t)) {}
    int64_t currentDelta() const { return stok::memoryStats(tag).currentBytes - before.currentBytes; }
    int64_t allocationsDelta() const { return stok::memoryStats(tag).allocations - before.allocations; }
    int64_t liveDelta() const { return stok::memoryStats(tag).liveAllocations - before.liveAllocations; }
};

} // namespace

TEST_CASE("Memory: every tag has a distinct, non-empty name") {
    std::set<std::string> names;
    for (int i = 0; i < stok::MEMORY_TAG_COUNT; ++i) {
        const std::string name = stok::memoryTagName(static_cast<MemoryTag>(i));
        CHECK_FALSE(name.empty());
        CHECK(name != "?");
        names.insert(name);
    }
    CHECK(names.size() == static_cast<size_t>(stok::MEMORY_TAG_COUNT));
}

TEST_CASE("Memory: tag statistics follow allocations and frees, and remember the peak") {
    const TagBaseline baseline(MemoryTag::Script);
    stok::memoryTrackAlloc(MemoryTag::Script, 1000);
    stok::memoryTrackAlloc(MemoryTag::Script, 500);
    CHECK(baseline.currentDelta() == 1500);
    CHECK(baseline.allocationsDelta() == 2);
    CHECK(baseline.liveDelta() == 2);
    CHECK(stok::memoryStats(MemoryTag::Script).peakBytes >= baseline.before.currentBytes + 1500);

    stok::memoryTrackFree(MemoryTag::Script, 1000);
    CHECK(baseline.currentDelta() == 500);
    CHECK(baseline.liveDelta() == 1);
    CHECK(baseline.allocationsDelta() == 2); // "allocations" counts every allocation ever made
    stok::memoryTrackFree(MemoryTag::Script, 500);
    CHECK(baseline.currentDelta() == 0);
    CHECK(stok::memoryStats(MemoryTag::Script).peakBytes >= baseline.before.currentBytes + 1500); // peak stays
}

TEST_CASE("Memory: tags are counted separately") {
    const TagBaseline audio(MemoryTag::Audio);
    const TagBaseline render(MemoryTag::Render);
    stok::memoryTrackAlloc(MemoryTag::Audio, 64);
    CHECK(audio.currentDelta() == 64);
    CHECK(render.currentDelta() == 0);
    stok::memoryTrackFree(MemoryTag::Audio, 64);
}

TEST_CASE("Memory: tag statistics are exact under concurrent use") {
    const TagBaseline baseline(MemoryTag::Physics);
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([] {
            for (int i = 0; i < 1000; ++i) {
                stok::memoryTrackAlloc(MemoryTag::Physics, 16);
                stok::memoryTrackFree(MemoryTag::Physics, 16);
            }
        });
    }
    for (auto &thread : threads) {
        thread.join();
    }
    CHECK(baseline.currentDelta() == 0);
    CHECK(baseline.liveDelta() == 0);
    CHECK(baseline.allocationsDelta() == 8000);
}

TEST_CASE("Memory: a TrackedAllocator reports a container's memory to its tag") {
    const TagBaseline baseline(MemoryTag::Assets);
    {
        std::vector<int64_t, stok::TrackedAllocator<int64_t, MemoryTag::Assets>> values;
        values.reserve(1000);
        // MSVC's debug STL also allocates a small "container proxy" through the allocator, so the
        // numbers below are exact only in optimized builds: allow for that extra block.
        const int64_t afterReserve = baseline.currentDelta();
        CHECK(afterReserve >= 8000);
        CHECK(afterReserve <= 8000 + 64);
        CHECK(baseline.allocationsDelta() >= 1);
        CHECK(baseline.allocationsDelta() <= 2);
        for (int i = 0; i < 1000; ++i) {
            values.push_back(i);
        }
        CHECK(baseline.currentDelta() == afterReserve); // no regrowth, nothing new reported
        values.push_back(1);                            // grows: new block allocated, old one freed
        CHECK(baseline.currentDelta() > afterReserve);
    }
    CHECK(baseline.currentDelta() == 0);
    CHECK(baseline.liveDelta() == 0);
}

TEST_CASE("Memory: FrameArena hands out aligned, non-overlapping memory and reports its tag") {
    const TagBaseline baseline(MemoryTag::Temp);
    {
        FrameArena arena(4096, MemoryTag::Temp);
        CHECK(arena.capacity() == 4096);
        CHECK(arena.used() == 0);
        CHECK(baseline.currentDelta() == 4096);
        CHECK(arena.tag() == MemoryTag::Temp);

        std::vector<std::pair<std::byte *, size_t>> blocks;
        for (const size_t alignment : {1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u}) {
            for (const size_t size : {1u, 3u, 17u}) {
                auto *p = static_cast<std::byte *>(arena.allocate(size, alignment));
                REQUIRE(p != nullptr);
                CHECK(aligned(p, alignment));
                std::memset(p, 0xAB, size); // the memory is really ours (ASan would object otherwise)
                blocks.emplace_back(p, size);
            }
        }
        for (size_t i = 0; i < blocks.size(); ++i) { // none overlap
            for (size_t j = i + 1; j < blocks.size(); ++j) {
                const bool apart = blocks[i].first + blocks[i].second <= blocks[j].first ||
                                   blocks[j].first + blocks[j].second <= blocks[i].first;
                CHECK(apart);
            }
        }
    }
    CHECK(baseline.currentDelta() == 0); // the block is returned
}

TEST_CASE("Memory: FrameArena create and allocateArray") {
    FrameArena arena(1024, MemoryTag::Temp);
    struct Point {
        float x, y;
        int id;
    };
    Point *p = arena.create<Point>(Point{1.5f, 2.5f, 7});
    REQUIRE(p != nullptr);
    CHECK(p->x == 1.5f);
    CHECK(p->id == 7);
    CHECK(aligned(p, alignof(Point)));

    double *values = arena.allocateArray<double>(10);
    REQUIRE(values != nullptr);
    CHECK(aligned(values, alignof(double)));
    for (int i = 0; i < 10; ++i) {
        values[i] = i * 0.5;
    }
    CHECK(values[9] == 4.5);
    CHECK(p->id == 7); // the array did not overwrite it
    CHECK(arena.used() >= sizeof(Point) + 10 * sizeof(double));

    CHECK(arena.allocate(0) != nullptr); // zero bytes is fine
}

TEST_CASE("Memory: FrameArena reset reuses the same memory and tracks the peak") {
    FrameArena arena(1024, MemoryTag::Temp);
    void *first = arena.allocate(100, 16);
    arena.allocate(200, 16);
    const size_t usedBefore = arena.used();
    CHECK(usedBefore >= 300);
    CHECK(arena.peak() == usedBefore);

    arena.reset();
    CHECK(arena.used() == 0);
    CHECK(arena.peak() == usedBefore); // the high-water mark survives resets
    CHECK(arena.allocate(100, 16) == first);

    arena.reset();
    arena.allocate(10, 1);
    CHECK(arena.peak() == usedBefore); // a smaller frame does not lower it
    arena.reset();
    arena.allocate(600, 1);
    CHECK(arena.peak() == 600);
}

TEST_CASE("Memory: FrameArena accepts an allocation that exactly fills it, and rejects one byte more") {
    FailureCapture capture;
    FrameArena arena(256, MemoryTag::Temp);
    // the block starts 64-aligned, so alignment 1 wastes nothing
    CHECK(arena.allocate(256, 1) != nullptr);
    CHECK(g_failures.empty());
    CHECK(arena.used() == 256);

    CHECK(arena.allocate(1, 1) == nullptr);
    REQUIRE(g_failures.size() == 1);
    CHECK(contains(g_failures[0], "frame arena overflow"));
    CHECK(contains(g_failures[0], "256 of 256"));
    CHECK(arena.used() == 256); // a failed allocation changes nothing

    arena.reset();
    g_failures.clear();
    CHECK(arena.allocate(257, 1) == nullptr);
    CHECK(g_failures.size() == 1);
}

TEST_CASE("Memory: FrameArena overflow cannot be fooled by huge sizes or counts") {
    FailureCapture capture;
    FrameArena arena(1024, MemoryTag::Temp);
    arena.allocate(8, 8);
    CHECK(arena.allocate(SIZE_MAX, 1) == nullptr);           // would wrap around if added carelessly
    CHECK(arena.allocate(SIZE_MAX - 4, 8) == nullptr);
    CHECK(arena.allocateArray<uint64_t>(SIZE_MAX / 4) == nullptr); // count * 8 overflows
    CHECK(g_failures.size() == 3);
    CHECK(arena.used() == 8);
}

TEST_CASE("Memory: FrameArena rejects an alignment that is not a power of two") {
    FailureCapture capture;
    FrameArena arena(1024, MemoryTag::Temp);
    CHECK(arena.allocate(8, 3) == nullptr);
    CHECK(arena.allocate(8, 0) == nullptr);
    CHECK(g_failures.size() == 2);
    CHECK(contains(g_failures[0], "power of two"));
}

#if STOK_ASSERTS_ENABLED
TEST_CASE("Memory: reset overwrites used memory in debug and development builds") {
    FrameArena arena(256, MemoryTag::Temp);
    auto *bytes = static_cast<uint8_t *>(arena.allocate(16, 1));
    std::memset(bytes, 0x11, 16);
    arena.reset();
    for (int i = 0; i < 16; ++i) {
        CHECK(bytes[i] == 0xDD); // a pointer kept across a reset no longer reads as valid data
    }
}
#endif

TEST_CASE("Memory: PoolAllocator hands out distinct aligned blocks until it is full") {
    const TagBaseline baseline(MemoryTag::Scene);
    {
        PoolAllocator pool(24, 32, 10, MemoryTag::Scene);
        CHECK(baseline.currentDelta() >= 10 * 32); // stride is the size rounded up to the alignment
        CHECK(pool.blockCount() == 10);

        std::set<void *> seen;
        std::vector<void *> blocks;
        for (int i = 0; i < 10; ++i) {
            void *block = pool.allocate();
            REQUIRE(block != nullptr);
            CHECK(aligned(block, 32));
            CHECK(pool.owns(block));
            CHECK(seen.insert(block).second); // never the same block twice
            std::memset(block, i, 24);
            blocks.push_back(block);
        }
        CHECK(pool.liveBlocks() == 10);
        for (int i = 0; i < 10; ++i) { // the blocks do not overlap: each still holds its own pattern
            for (int b = 0; b < 24; ++b) {
                CHECK(static_cast<uint8_t *>(blocks[static_cast<size_t>(i)])[b] == static_cast<uint8_t>(i));
            }
        }

        CHECK(pool.allocate() == nullptr);
        CHECK(pool.allocate() == nullptr);
        CHECK(pool.exhaustedCount() == 2);
        CHECK(pool.peakLiveBlocks() == 10);
        for (void *block : blocks) {
            pool.free(block);
        }
        CHECK(pool.liveBlocks() == 0);
    }
    CHECK(baseline.currentDelta() == 0);
}

TEST_CASE("Memory: PoolAllocator reuses the most recently freed block first") {
    PoolAllocator pool(16, 16, 4, MemoryTag::Scene);
    void *a = pool.allocate();
    void *b = pool.allocate();
    void *c = pool.allocate();
    pool.free(b);
    CHECK(pool.allocate() == b);
    pool.free(a);
    pool.free(c);
    CHECK(pool.allocate() == c); // last freed, first reused
    CHECK(pool.allocate() == a);
    CHECK(pool.peakLiveBlocks() == 3);
}

TEST_CASE("Memory: PoolAllocator catches double frees, foreign pointers and interior pointers") {
    FailureCapture capture;
    PoolAllocator pool(32, 16, 4, MemoryTag::Scene);
    PoolAllocator other(32, 16, 4, MemoryTag::Scene);
    void *block = pool.allocate();
    void *keep = pool.allocate();
    REQUIRE(block != nullptr);

    pool.free(block);
    CHECK(g_failures.empty());
    pool.free(block); // double free
    REQUIRE(g_failures.size() == 1);
    CHECK(contains(g_failures[0], "double free"));
    CHECK(pool.liveBlocks() == 1); // the free list was not corrupted by the second free

    void *foreign = other.allocate();
    pool.free(foreign);
    CHECK(g_failures.size() == 2);
    CHECK(contains(g_failures[1], "does not belong"));

    pool.free(static_cast<std::byte *>(keep) + 5);
    CHECK(g_failures.size() == 3);
    CHECK(contains(g_failures[2], "inside a block"));

    int onTheStack = 0;
    pool.free(&onTheStack);
    CHECK(g_failures.size() == 4);

    pool.free(nullptr); // freeing nullptr is allowed, like free()
    CHECK(g_failures.size() == 4);
    CHECK(pool.liveBlocks() == 1);

    // the pool still hands out each remaining block exactly once
    std::set<void *> blocks;
    for (void *p; (p = pool.allocate()) != nullptr;) {
        blocks.insert(p);
    }
    CHECK(blocks.size() == 3);
    CHECK(blocks.count(keep) == 0);
    pool.free(keep);
    other.free(foreign);
}

TEST_CASE("Memory: PoolAllocator rejects impossible parameters") {
    FailureCapture capture;
    PoolAllocator zeroSize(0, 16, 4, MemoryTag::Scene);
    PoolAllocator zeroCount(16, 16, 0, MemoryTag::Scene);
    PoolAllocator badAlignment(16, 24, 4, MemoryTag::Scene);
    CHECK(g_failures.size() == 3);
    CHECK(contains(g_failures[0], "invalid pool"));
}

TEST_CASE("Memory: ObjectPool constructs and destroys objects and reports when it is full") {
    static int alive = 0;
    struct Tracked {
        int value;
        explicit Tracked(int v) : value(v) { ++alive; }
        ~Tracked() { --alive; }
    };
    alive = 0;
    {
        ObjectPool<Tracked> pool(3, MemoryTag::Scene);
        Tracked *a = pool.create(10);
        Tracked *b = pool.create(20);
        Tracked *c = pool.create(30);
        REQUIRE((a && b && c));
        CHECK(alive == 3);
        CHECK(a->value == 10);
        CHECK(c->value == 30);
        CHECK(pool.create(40) == nullptr); // full
        pool.destroy(b);
        CHECK(alive == 2);
        Tracked *d = pool.create(50);
        CHECK(d == b); // the slot is reused
        CHECK(d->value == 50);
        pool.destroy(a);
        pool.destroy(c);
        pool.destroy(d);
        pool.destroy(nullptr); // harmless
    }
    CHECK(alive == 0);
}

#if STOK_ASSERTS_ENABLED
TEST_CASE("Memory: destroying an ObjectPool with live objects is reported") {
    FailureCapture capture;
    {
        ObjectPool<int> pool(2, MemoryTag::Scene);
        pool.create(1);
        pool.create(2);
    }
    REQUIRE(g_failures.size() == 1);
    CHECK(contains(g_failures[0], "2 live object(s)"));
}
#endif

TEST_CASE("Memory: the allocation counter really counts (negative controls)") {
    {
        AllocationScope scope;
        auto *leak = new int(5);
        CHECK(scope.count() == 1);
        delete leak;
    }
    {
        AllocationScope scope;
        std::vector<int> values;
        for (int i = 0; i < 100; ++i) {
            values.push_back(i);
        }
        CHECK(scope.count() > 1); // growth reallocates several times
    }
    {
        AllocationScope scope;
        std::string text(100, 'x'); // too long for the small-string buffer
        CHECK(scope.count() >= 1);  // (the debug STL adds a container proxy: 2 there)
    }
    {
        AllocationScope scope;
        FrameArena arena(512, MemoryTag::Temp); // an arena's own block is one (aligned) allocation
        CHECK(scope.count() == 1);
    }
    // another thread's allocations are not counted here
    AllocationScope scope;
    std::thread other([] { std::vector<int> v(1000); });
    other.join();
    CHECK(scope.count() < 4); // at most std::thread's own bookkeeping on THIS thread; the 4 KB vector is not counted
}

TEST_CASE("Memory: a simulated frame using arena and pools makes zero heap allocations") {
    // setup: everything that allocates happens here, once
    FrameArena arena(64 * 1024, MemoryTag::Temp);
    struct Particle {
        float position[3];
        float velocity[3];
        uint32_t id;
    };
    ObjectPool<Particle> particles(256, MemoryTag::Scene);
    PoolAllocator events(64, 16, 128, MemoryTag::Scene);
    std::vector<Particle *> live;
    live.reserve(256); // growth would allocate, so reserve up front like a real system does

    double checksum = 0.0;
    AllocationScope scope;
    for (int frame = 0; frame < 1000; ++frame) {
        arena.reset();

        // temporary per-frame data from the arena
        float *distances = arena.allocateArray<float>(512);
        for (int i = 0; i < 512; ++i) {
            distances[i] = static_cast<float>(i * frame % 97);
        }
        auto *visible = arena.allocateArray<uint32_t>(512);
        uint32_t visibleCount = 0;
        for (uint32_t i = 0; i < 512; ++i) {
            if (distances[i] < 50.0f) {
                visible[visibleCount++] = i;
            }
        }

        // objects that live across frames come from pools
        for (int i = 0; i < 4 && live.size() < 256; ++i) {
            Particle *p = particles.create(Particle{{0, 0, 0}, {1, 2, 3}, static_cast<uint32_t>(frame)});
            if (p) {
                live.push_back(p);
            }
        }
        while (live.size() > 200) {
            particles.destroy(live.back());
            live.pop_back();
        }
        void *event = events.allocate();
        if (event) {
            std::memset(event, frame & 0xFF, 64);
            events.free(event);
        }
        checksum += visibleCount + live.size();
    }
    CHECK(scope.count() == 0); // not one trip to the heap in 1000 frames
    CHECK(checksum > 0.0);

    for (Particle *p : live) {
        particles.destroy(p);
    }
}
