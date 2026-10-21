#include "stok/core/event_bus.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <unordered_map>
#include <vector>

namespace stok {

namespace {

struct Handler {
    uint64_t id = 0;
    std::function<void(const void *)> function;
    bool alive = true;
};

struct Channel {
    std::vector<std::shared_ptr<Handler>> handlers;
    int dispatching = 0; // nesting depth of dispatches of this type
    bool dirty = false;  // handlers died during a dispatch: compact when it ends
};

struct Queued {
    std::type_index type;
    std::shared_ptr<const void> event;
};

} // namespace

struct EventBus::Impl {
    std::unordered_map<std::type_index, Channel> channels;
    std::vector<Queued> queue;
    uint64_t nextId = 1;
    Stats stats;
};

EventBus::Subscription &EventBus::Subscription::operator=(Subscription &&other) noexcept {
    if (this != &other) {
        reset();
        bus_ = std::move(other.bus_);
        type_ = other.type_;
        id_ = other.id_;
        other.bus_.reset();
        other.id_ = 0;
    }
    return *this;
}

bool EventBus::Subscription::active() const {
    return id_ != 0 && !bus_.expired();
}

void EventBus::Subscription::reset() {
    if (const std::shared_ptr<Impl> impl = bus_.lock()) {
        const auto found = impl->channels.find(type_);
        if (found != impl->channels.end()) {
            Channel &channel = found->second;
            for (auto it = channel.handlers.begin(); it != channel.handlers.end(); ++it) {
                if ((*it)->id != id_) {
                    continue;
                }
                --impl->stats.subscriptions;
                if (channel.dispatching > 0) { // a dispatch is walking the list: only mark, compact when it ends
                    (*it)->alive = false;
                    channel.dirty = true;
                } else {
                    channel.handlers.erase(it);
                }
                break;
            }
        }
    }
    bus_.reset();
    id_ = 0;
}

EventBus::EventBus() : impl_(std::make_shared<Impl>()) {}
EventBus::~EventBus() {
    if (!impl_->queue.empty()) {
        STOK_LOG_WARN(Core, "event bus destroyed with {} queued events that were never flushed", impl_->queue.size());
    }
}

EventBus::Subscription EventBus::add(std::type_index type, std::function<void(const void *)> handler) {
    auto entry = std::make_shared<Handler>();
    entry->id = impl_->nextId++;
    entry->function = std::move(handler);
    impl_->channels[type].handlers.push_back(entry);
    ++impl_->stats.subscriptions;
    return Subscription(impl_, type, entry->id);
}

void EventBus::dispatch(std::type_index type, const void *event, bool counted) {
    if (counted) {
        ++impl_->stats.published;
    }
    const auto found = impl_->channels.find(type);
    if (found == impl_->channels.end()) {
        return;
    }
    Channel &channel = found->second; // unordered_map references stay valid when other channels are added
    ++channel.dispatching;
    const size_t count = channel.handlers.size(); // handlers added by a handler first see the next event
    for (size_t i = 0; i < count; ++i) {
        const std::shared_ptr<Handler> handler = channel.handlers[i]; // a copy: the list may grow (and only grow) while this runs
        if (handler->alive) {
            ++impl_->stats.delivered;
            handler->function(event);
        }
    }
    if (--channel.dispatching == 0 && channel.dirty) {
        channel.handlers.erase(std::remove_if(channel.handlers.begin(), channel.handlers.end(), [](const auto &h) { return !h->alive; }),
                               channel.handlers.end());
        channel.dirty = false;
    }
}

void EventBus::enqueueErased(std::type_index type, std::shared_ptr<const void> event) {
    ++impl_->stats.published;
    impl_->queue.push_back({type, std::move(event)});
    impl_->stats.queuedNow = static_cast<int64_t>(impl_->queue.size());
}

int64_t EventBus::flush() {
    ++impl_->stats.flushes;
    if (impl_->queue.empty()) {
        return 0;
    }
    STOK_PROFILE_ZONE("EventBus::flush");
    std::vector<Queued> batch;
    batch.swap(impl_->queue); // events queued by the handlers wait for the next flush
    impl_->stats.queuedNow = 0;
    for (const Queued &queued : batch) {
        dispatch(queued.type, queued.event.get(), false);
    }
    return static_cast<int64_t>(batch.size());
}

EventBus::Stats EventBus::stats() const {
    Stats result = impl_->stats;
    result.queuedNow = static_cast<int64_t>(impl_->queue.size());
    return result;
}

void EventBus::publishStats(FrameStats &out) const {
    const Stats s = stats();
    out.setCounter("events.published", s.published);
    out.setCounter("events.delivered", s.delivered);
    out.setCounter("events.flushes", s.flushes);
    out.setCounter("events.queued_now", s.queuedNow);
    out.setCounter("events.subscriptions", s.subscriptions);
}

} // namespace stok
