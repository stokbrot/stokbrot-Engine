// Task 4.6: the typed event bus.
#include "stok/core/event_bus.hpp"
#include "stok/core/frame_stats.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using stok::EventBus;

namespace {

struct Ping {
    int value = 0;
};

struct Pong {
    std::string text;
};

} // namespace

TEST_CASE("EventBus: handlers of a type run in subscription order, other types are not involved") {
    EventBus bus;
    std::vector<std::string> log;
    auto first = bus.subscribe<Ping>([&](const Ping &p) { log.push_back("first " + std::to_string(p.value)); });
    auto second = bus.subscribe<Ping>([&](const Ping &p) { log.push_back("second " + std::to_string(p.value)); });
    auto other = bus.subscribe<Pong>([&](const Pong &p) { log.push_back("pong " + p.text); });
    bus.publish(Ping{1});
    bus.publish(Pong{"x"});
    bus.publish(Ping{2});
    CHECK(log == std::vector<std::string>{"first 1", "second 1", "pong x", "first 2", "second 2"});
    const EventBus::Stats stats = bus.stats();
    CHECK(stats.published == 3);
    CHECK(stats.delivered == 5);
    CHECK(stats.subscriptions == 3);
}

TEST_CASE("EventBus: an event nobody listens to is counted and dropped") {
    EventBus bus;
    bus.publish(Ping{1});
    CHECK(bus.stats().published == 1);
    CHECK(bus.stats().delivered == 0);
}

TEST_CASE("EventBus: destroying or resetting a subscription stops delivery") {
    EventBus bus;
    int calls = 0;
    {
        auto sub = bus.subscribe<Ping>([&](const Ping &) { ++calls; });
        CHECK(sub.active());
        bus.publish(Ping{});
        CHECK(calls == 1);
    }
    bus.publish(Ping{});
    CHECK(calls == 1);
    CHECK(bus.stats().subscriptions == 0);

    auto sub = bus.subscribe<Ping>([&](const Ping &) { ++calls; });
    auto moved = std::move(sub);
    CHECK_FALSE(sub.active());
    CHECK(moved.active());
    moved.reset();
    moved.reset(); // twice is fine
    bus.publish(Ping{});
    CHECK(calls == 1);
}

TEST_CASE("EventBus: unsubscribing inside a handler is safe, also the running one and ones that come later in the same dispatch") {
    EventBus bus;
    std::vector<std::string> log;
    EventBus::Subscription a, b, c;
    a = bus.subscribe<Ping>([&](const Ping &) {
        log.push_back("a");
        a.reset(); // removes itself
        b.reset(); // removes the next one before it ran: it is not called for this event
    });
    b = bus.subscribe<Ping>([&](const Ping &) { log.push_back("b"); });
    c = bus.subscribe<Ping>([&](const Ping &) { log.push_back("c"); });
    bus.publish(Ping{});
    CHECK(log == std::vector<std::string>{"a", "c"});
    log.clear();
    bus.publish(Ping{});
    CHECK(log == std::vector<std::string>{"c"});
    CHECK(bus.stats().subscriptions == 1);
}

TEST_CASE("EventBus: a handler added during a dispatch first sees the next event") {
    EventBus bus;
    std::vector<std::string> log;
    EventBus::Subscription late;
    auto adder = bus.subscribe<Ping>([&](const Ping &) {
        log.push_back("adder");
        if (!late.active()) {
            late = bus.subscribe<Ping>([&](const Ping &) { log.push_back("late"); });
        }
    });
    bus.publish(Ping{});
    CHECK(log == std::vector<std::string>{"adder"});
    bus.publish(Ping{});
    CHECK(log == std::vector<std::string>{"adder", "adder", "late"});
}

TEST_CASE("EventBus: a handler may publish the same type again (nested dispatch)") {
    EventBus bus;
    std::vector<int> seen;
    auto sub = bus.subscribe<Ping>([&](const Ping &p) {
        seen.push_back(p.value);
        if (p.value < 3) {
            bus.publish(Ping{p.value + 1});
        }
    });
    bus.publish(Ping{1});
    CHECK(seen == std::vector<int>{1, 2, 3});
}

TEST_CASE("EventBus: queued events are delivered at the flush, in order, and not before") {
    EventBus bus;
    std::vector<std::string> log;
    auto ping = bus.subscribe<Ping>([&](const Ping &p) { log.push_back("ping " + std::to_string(p.value)); });
    auto pong = bus.subscribe<Pong>([&](const Pong &p) { log.push_back("pong " + p.text); });
    bus.enqueue(Ping{1});
    bus.enqueue(Pong{"a"});
    bus.enqueue(Ping{2});
    CHECK(log.empty());
    CHECK(bus.stats().queuedNow == 3);
    CHECK(bus.stats().published == 3);
    CHECK(bus.flush() == 3);
    CHECK(log == std::vector<std::string>{"ping 1", "pong a", "ping 2"});
    CHECK(bus.stats().queuedNow == 0);
    CHECK(bus.flush() == 0);
}

TEST_CASE("EventBus: events queued by a handler during a flush wait for the next flush") {
    EventBus bus;
    std::vector<int> seen;
    auto sub = bus.subscribe<Ping>([&](const Ping &p) {
        seen.push_back(p.value);
        if (p.value < 3) {
            bus.enqueue(Ping{p.value + 1});
        }
    });
    bus.enqueue(Ping{1});
    CHECK(bus.flush() == 1);
    CHECK(seen == std::vector<int>{1});
    CHECK(bus.flush() == 1);
    CHECK(bus.flush() == 1);
    CHECK(bus.flush() == 0);
    CHECK(seen == std::vector<int>{1, 2, 3});
}

TEST_CASE("EventBus: a subscription that outlives its bus does nothing") {
    EventBus::Subscription sub;
    {
        EventBus bus;
        sub = bus.subscribe<Ping>([](const Ping &) {});
        CHECK(sub.active());
    }
    CHECK_FALSE(sub.active());
    sub.reset();
}

TEST_CASE("EventBus: the stats are published as counters") {
    EventBus bus;
    auto sub = bus.subscribe<Ping>([](const Ping &) {});
    bus.publish(Ping{});
    bus.enqueue(Ping{});
    bus.flush();
    stok::FrameStats stats;
    bus.publishStats(stats);
    // the counters are read back from the JSON the player writes
    std::string error;
    const auto path = std::filesystem::temp_directory_path() / "stok_event_bus_stats.json";
    REQUIRE(stats.writeJson(path, &error));
    std::ifstream in(path);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(text.find("\"events.published\": 2") != std::string::npos);
    CHECK(text.find("\"events.delivered\": 2") != std::string::npos);
    CHECK(text.find("\"events.subscriptions\": 1") != std::string::npos);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}
