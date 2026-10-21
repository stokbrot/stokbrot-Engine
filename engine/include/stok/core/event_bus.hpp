#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <typeindex>
#include <utility>

// Typed events (Task 4.6): systems that must not know each other (physics -> gameplay, damage -> UI, script -> audio) talk through a bus.
//
//   stok::EventBus bus;
//   stok::EventBus::Subscription sub = bus.subscribe<Damage>([](const Damage &d) { ... });   // the handler lives until `sub` is destroyed
//   bus.publish(Damage{...});          // immediate: every handler runs before publish() returns
//   bus.enqueue(Damage{...});          // queued: nobody runs until flush(); the World flushes after every stage
//   bus.flush();
//
// Rules:
//  - Handlers of one event type run in subscription order. Events are plain structs, any copyable type is an event type.
//  - Unsubscribing (destroying or reset()ing the Subscription) is safe at any time, also from inside a handler, also of the handler that is
//    running: a handler removed during a dispatch is not called again, not even for the same event. A handler added during a dispatch first
//    sees the next event.
//  - flush() delivers the events queued so far, in the order they were queued. Events queued by handlers during a flush wait for the next
//    flush (a stage boundary), so a flush always ends.
//  - A Subscription may outlive its bus (it then does nothing). Not thread-safe: use the bus on one thread (the World's main thread);
//    physics, audio and script code publish from the main thread, or enqueue after joining their jobs.
// Stats: events.published (publish + enqueue), events.delivered (handler calls), events.queued_now, events.subscriptions.

namespace stok {

class FrameStats;

class STOK_API EventBus {
  public:
    struct Stats {
        int64_t published = 0;     // publish() and enqueue() calls
        int64_t delivered = 0;     // handler invocations
        int64_t flushes = 0;
        int64_t queuedNow = 0;     // enqueued, not yet flushed
        int64_t subscriptions = 0; // handlers alive now
    };

    struct Impl;

    // Removes its handler when destroyed. Movable, not copyable.
    class STOK_API Subscription {
      public:
        Subscription() = default;
        ~Subscription() { reset(); }
        Subscription(Subscription &&other) noexcept { *this = std::move(other); }
        Subscription &operator=(Subscription &&other) noexcept;
        Subscription(const Subscription &) = delete;
        Subscription &operator=(const Subscription &) = delete;

        bool active() const;
        void reset(); // unsubscribe now; does nothing for an empty subscription

      private:
        friend class EventBus;
        Subscription(std::weak_ptr<Impl> bus, std::type_index type, uint64_t id) : bus_(std::move(bus)), type_(type), id_(id) {}

        std::weak_ptr<Impl> bus_;
        std::type_index type_ = typeid(void);
        uint64_t id_ = 0;
    };

    EventBus();
    ~EventBus();
    EventBus(const EventBus &) = delete;
    EventBus &operator=(const EventBus &) = delete;

    template <class T>
    [[nodiscard]] Subscription subscribe(std::function<void(const T &)> handler) {
        return add(typeid(T), [handler = std::move(handler)](const void *event) { handler(*static_cast<const T *>(event)); });
    }

    template <class T>
    void publish(const T &event) {
        dispatch(typeid(T), &event, true);
    }

    template <class T>
    void enqueue(T event) {
        enqueueErased(typeid(T), std::make_shared<T>(std::move(event)));
    }

    // Delivers every queued event; returns how many events were delivered (not handler calls).
    int64_t flush();

    Stats stats() const;
    void publishStats(FrameStats &out) const;

  private:
    [[nodiscard]] Subscription add(std::type_index type, std::function<void(const void *)> handler);
    void dispatch(std::type_index type, const void *event, bool counted);
    void enqueueErased(std::type_index type, std::shared_ptr<const void> event);

    std::shared_ptr<Impl> impl_;
};

} // namespace stok
