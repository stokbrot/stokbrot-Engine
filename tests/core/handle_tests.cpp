#include "stok/core/handle.hpp"

#include "support/alloc_counter.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <concepts>
#include <cstdint>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <vector>

namespace {

using stok::MemoryTag;
using stok::test::AllocationScope;

struct WidgetTag;
struct GadgetTag;
using WidgetHandle = stok::Handle<WidgetTag>;
using GadgetHandle = stok::Handle<GadgetTag>;

struct Widget {
    int value;
    explicit Widget(int v) : value(v) { ++alive; }
    ~Widget() { --alive; }
    static inline int alive = 0;
};

// neither copyable nor movable: the pool must construct objects in place and never move them
struct Pinned {
    std::atomic<int> counter{0};
    explicit Pinned(int start) : counter(start) {}
};

// handles of different kinds must not mix, checked at compile time
static_assert(!std::is_convertible_v<WidgetHandle, GadgetHandle>);
static_assert(!std::is_convertible_v<GadgetHandle, WidgetHandle>);
static_assert(!std::is_constructible_v<WidgetHandle, GadgetHandle>);
static_assert(!std::equality_comparable_with<WidgetHandle, GadgetHandle>);
static_assert(!std::is_convertible_v<uint64_t, WidgetHandle>); // no accidental conversion from numbers
static_assert(std::is_trivially_copyable_v<WidgetHandle>);
static_assert(sizeof(WidgetHandle) == 8);
static_assert(std::is_nothrow_default_constructible_v<WidgetHandle>);

} // namespace

TEST_CASE("Handle: the default handle is null, never valid, and compares equal to itself") {
    const WidgetHandle null;
    CHECK(null.isNull());
    CHECK(null == WidgetHandle());
    CHECK(null.index() == WidgetHandle::NULL_INDEX);

    stok::HandlePool<Widget, WidgetTag> pool;
    CHECK(pool.get(null) == nullptr);
    CHECK_FALSE(pool.isAlive(null));
    CHECK_FALSE(pool.destroy(null));
    CHECK(pool.size() == 0);

    const auto handle = pool.create(1);
    CHECK_FALSE(handle.isNull());
    CHECK(handle != null);
    CHECK(pool.get(null) == nullptr); // still null once the pool has objects
}

TEST_CASE("Handle: create, get and destroy") {
    Widget::alive = 0;
    stok::HandlePool<Widget, WidgetTag> pool;
    const auto a = pool.create(10);
    const auto b = pool.create(20);
    CHECK(pool.size() == 2);
    CHECK(Widget::alive == 2);
    REQUIRE(pool.get(a) != nullptr);
    CHECK(pool.get(a)->value == 10);
    CHECK(pool.get(b)->value == 20);
    CHECK(pool.get(a) != pool.get(b));

    pool.get(a)->value = 11;
    CHECK(std::as_const(pool).get(a)->value == 11); // const access

    CHECK(pool.destroy(a));
    CHECK(Widget::alive == 1);
    CHECK(pool.size() == 1);
    CHECK(pool.get(b)->value == 20); // the other object is untouched
}

TEST_CASE("Handle: a stale handle fails cleanly, including after the slot is reused") {
    stok::HandlePool<Widget, WidgetTag> pool;
    const auto old = pool.create(1);
    REQUIRE(pool.destroy(old));

    CHECK(pool.get(old) == nullptr);
    CHECK_FALSE(pool.isAlive(old));
    CHECK_FALSE(pool.destroy(old)); // a double destroy is harmless
    CHECK_FALSE(pool.destroy(old));
    CHECK(pool.size() == 0);

    const auto fresh = pool.create(2); // takes the same slot
    CHECK(fresh.index() == old.index());
    CHECK(fresh.generation() != old.generation());
    CHECK(pool.get(old) == nullptr); // the old handle must not see the new object
    CHECK_FALSE(pool.destroy(old));  // nor destroy it
    REQUIRE(pool.get(fresh) != nullptr);
    CHECK(pool.get(fresh)->value == 2);
    CHECK(pool.size() == 1);
}

TEST_CASE("Handle: every reuse of a slot bumps the generation, so each old handle stays stale") {
    stok::HandlePool<Widget, WidgetTag> pool;
    std::vector<WidgetHandle> history;
    for (int i = 0; i < 50; ++i) {
        const auto handle = pool.create(i);
        for (const auto &earlier : history) {
            CHECK(earlier.index() == handle.index()); // one slot, reused every time
            CHECK(earlier.generation() < handle.generation());
            CHECK(pool.get(earlier) == nullptr);
        }
        history.push_back(handle);
        pool.destroy(handle);
    }
}

TEST_CASE("Handle: the most recently freed slot is reused first, new slots go in index order") {
    stok::HandlePool<Widget, WidgetTag> pool;
    const auto a = pool.create(0);
    const auto b = pool.create(1);
    const auto c = pool.create(2);
    CHECK(a.index() == 0);
    CHECK(b.index() == 1);
    CHECK(c.index() == 2);
    pool.destroy(a);
    pool.destroy(c);
    CHECK(pool.create(3).index() == c.index()); // last freed
    CHECK(pool.create(4).index() == a.index());
    CHECK(pool.create(5).index() == 3);         // then fresh slots
}

TEST_CASE("Handle: objects never move, even while the pool grows, and need not be movable") {
    stok::HandlePool<Pinned, WidgetTag> pool;
    const auto first = pool.create(7);
    Pinned *address = pool.get(first);
    REQUIRE(address != nullptr);
    std::vector<stok::Handle<WidgetTag>> more;
    for (int i = 0; i < 10000; ++i) { // many chunks
        more.push_back(pool.create(i));
    }
    CHECK(pool.get(first) == address); // same address after growth
    CHECK(address->counter == 7);
    CHECK(pool.size() == 10001);
    CHECK(pool.capacity() >= 10001);
    for (int i = 0; i < 10000; ++i) {
        CHECK(pool.get(more[static_cast<size_t>(i)])->counter == i);
    }
}

TEST_CASE("Handle: destructors run on destroy, clear and when the pool goes away") {
    Widget::alive = 0;
    {
        stok::HandlePool<Widget, WidgetTag> pool;
        const auto a = pool.create(1);
        const auto b = pool.create(2);
        const auto c = pool.create(3);
        CHECK(Widget::alive == 3);
        pool.destroy(b);
        CHECK(Widget::alive == 2);

        pool.clear();
        CHECK(Widget::alive == 0);
        CHECK(pool.size() == 0);
        CHECK(pool.get(a) == nullptr); // clear() makes every handle stale
        CHECK(pool.get(c) == nullptr);
        pool.clear(); // clearing an empty pool is fine

        pool.create(4);
        pool.create(5);
        CHECK(Widget::alive == 2);
    } // the pool's destructor destroys the two that are left
    CHECK(Widget::alive == 0);
}

TEST_CASE("Handle: forEach visits exactly the live objects in slot order") {
    stok::HandlePool<Widget, WidgetTag> pool;
    std::vector<WidgetHandle> handles;
    for (int i = 0; i < 10; ++i) {
        handles.push_back(pool.create(i));
    }
    pool.destroy(handles[3]);
    pool.destroy(handles[7]);

    std::vector<int> seen;
    pool.forEach([&](WidgetHandle handle, Widget &widget) {
        CHECK(pool.get(handle) == &widget); // the handle passed in is the real one
        seen.push_back(widget.value);
    });
    CHECK(seen == std::vector<int>{0, 1, 2, 4, 5, 6, 8, 9});

    int sum = 0;
    std::as_const(pool).forEach([&](WidgetHandle, const Widget &widget) { sum += widget.value; });
    CHECK(sum == 0 + 1 + 2 + 4 + 5 + 6 + 8 + 9);
}

TEST_CASE("Handle: raw() round-trips and handles work as hash keys and in ordered containers") {
    stok::HandlePool<Widget, WidgetTag> pool;
    const auto a = pool.create(1);
    pool.destroy(a);
    const auto b = pool.create(2); // same index, generation 2

    CHECK(WidgetHandle::fromRaw(b.raw()) == b);
    CHECK(WidgetHandle::fromRaw(a.raw()) == a);
    CHECK(a.raw() != b.raw());
    CHECK(pool.get(WidgetHandle::fromRaw(b.raw()))->value == 2);
    CHECK(pool.get(WidgetHandle::fromRaw(a.raw())) == nullptr);
    CHECK(WidgetHandle::fromRaw(WidgetHandle().raw()).isNull());

    std::unordered_set<WidgetHandle> hashed{a, b, WidgetHandle()};
    CHECK(hashed.size() == 3);
    CHECK(hashed.count(b) == 1);
    std::set<WidgetHandle> ordered{b, a};
    CHECK(*ordered.begin() == a); // ordered by index, then generation
}

TEST_CASE("Handle: a slot that runs out of generations is retired, never reused") {
    stok::HandlePool<Widget, WidgetTag> pool;
    const auto first = pool.create(0);
    pool.destroy(first);
    REQUIRE(first.index() == 0);

    // two reuses left before the generation counter would reach its maximum
    pool.testingSetGeneration(0, std::numeric_limits<uint32_t>::max() - 2);
    const auto second = pool.create(1);
    CHECK(second.index() == 0);
    CHECK(second.generation() == std::numeric_limits<uint32_t>::max() - 2);
    pool.destroy(second);
    CHECK(pool.retiredSlots() == 0);

    const auto third = pool.create(2); // the last handle this slot can issue
    CHECK(third.index() == 0);
    CHECK(third.generation() == std::numeric_limits<uint32_t>::max() - 1);
    pool.destroy(third);
    CHECK(pool.retiredSlots() == 1);

    // slot 0 is gone for good: no create ever returns it, and the old handles stay stale
    std::set<uint32_t> indices;
    std::vector<WidgetHandle> created;
    for (int i = 0; i < 600; ++i) { // more than two chunks
        created.push_back(pool.create(i));
        indices.insert(created.back().index());
    }
    CHECK(indices.count(0) == 0);
    CHECK(indices.size() == 600);
    CHECK(pool.get(first) == nullptr);
    CHECK(pool.get(second) == nullptr);
    CHECK(pool.get(third) == nullptr);
}

constexpr uint32_t SHADOW_SEED = 12345; // fixed: a failing run can be replayed exactly

void runShadowModel(int steps, uint32_t seed) {
    std::printf("[handle] randomized shadow model: seed=%u steps=%d\n", seed, steps);
    stok::HandlePool<Widget, WidgetTag> pool;
    std::map<uint64_t, int> live;   // raw handle -> expected value
    std::vector<WidgetHandle> dead; // every handle ever destroyed
    std::mt19937 random(seed);

    for (int step = 0; step < steps; ++step) {
        const uint32_t action = random() % 100;
        if (action < 55 || live.empty()) {
            const int value = static_cast<int>(random());
            const auto handle = pool.create(value);
            REQUIRE(live.emplace(handle.raw(), value).second); // a handle is never issued twice while alive
        } else if (action < 95) {
            auto it = live.begin();
            std::advance(it, static_cast<long>(random() % live.size()));
            const auto handle = WidgetHandle::fromRaw(it->first);
            REQUIRE(pool.destroy(handle));
            dead.push_back(handle);
            live.erase(it);
        } else if (!dead.empty()) { // poke at a random dead handle
            const auto stale = dead[random() % dead.size()];
            REQUIRE(pool.get(stale) == nullptr);
            REQUIRE_FALSE(pool.destroy(stale));
        }
        REQUIRE(pool.size() == live.size());
    }

    for (const auto &[raw, value] : live) { // every live handle still resolves to its own value
        const Widget *widget = pool.get(WidgetHandle::fromRaw(raw));
        REQUIRE(widget != nullptr);
        CHECK(widget->value == value);
    }
    for (const auto &handle : dead) { // and no dead handle resolves to anything
        REQUIRE(pool.get(handle) == nullptr);
    }
    CHECK(live.size() > 10);   // the run exercised something
    CHECK(dead.size() > 100);
}

TEST_CASE("Handle: randomized create/destroy checked against a shadow model") {
    runShadowModel(5000, SHADOW_SEED);
}

TEST_CASE("Handle: randomized create/destroy, full-size stress run (slow)" * doctest::test_suite("slow")) {
    runShadowModel(200000, SHADOW_SEED);
}

TEST_CASE("Handle: reserved pools create and destroy without touching the heap") {
    stok::HandlePool<Pinned, WidgetTag> pool;
    pool.reserve(1000);
    CHECK(pool.capacity() >= 1000);
    std::vector<stok::Handle<WidgetTag>> handles;
    handles.reserve(1000);

    AllocationScope scope;
    for (int round = 0; round < 10; ++round) {
        for (int i = 0; i < 1000; ++i) {
            handles.push_back(pool.create(i));
        }
        for (const auto handle : handles) {
            pool.destroy(handle);
        }
        handles.clear();
    }
    CHECK(scope.count() == 0);
}

TEST_CASE("Handle: the pool reports its slot memory to its memory tag") {
    const auto before = stok::memoryStats(MemoryTag::Scene);
    {
        stok::HandlePool<Widget, WidgetTag> pool(MemoryTag::Scene);
        CHECK(stok::memoryStats(MemoryTag::Scene).currentBytes == before.currentBytes); // nothing until needed
        pool.create(1);
        CHECK(stok::memoryStats(MemoryTag::Scene).currentBytes > before.currentBytes);
        pool.clear();
    }
    CHECK(stok::memoryStats(MemoryTag::Scene).currentBytes == before.currentBytes);
    CHECK(stok::memoryStats(MemoryTag::Scene).liveAllocations == before.liveAllocations);
}

TEST_CASE("Handle: several threads may read a pool at once while nobody modifies it") {
    stok::HandlePool<Pinned, WidgetTag> pool;
    std::vector<stok::Handle<WidgetTag>> handles;
    for (int i = 0; i < 1000; ++i) {
        handles.push_back(pool.create(i));
    }
    for (int i = 0; i < 1000; i += 2) {
        pool.destroy(handles[static_cast<size_t>(i)]);
    }

    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&] {
            for (int repeat = 0; repeat < 200; ++repeat) {
                for (int i = 0; i < 1000; ++i) {
                    const Pinned *p = std::as_const(pool).get(handles[static_cast<size_t>(i)]);
                    if ((i % 2 == 0) != (p == nullptr) || (p && p->counter != i)) {
                        ++bad;
                    }
                }
            }
        });
    }
    for (auto &thread : threads) {
        thread.join();
    }
    CHECK(bad == 0);
}
