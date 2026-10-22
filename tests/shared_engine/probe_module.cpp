#include "probe_module.hpp"

#include "stok/core/log.hpp"

namespace {

stok::EventBus::Subscription gSubscription;

} // namespace

void probeAddComponent(entt::registry &registry, entt::entity entity, int value) {
    registry.emplace_or_replace<ProbeComponent>(entity, ProbeComponent{value});
}

int probeCountComponents(const entt::registry &registry) {
    int count = 0;
    for (auto entity : registry.view<const ProbeComponent>()) {
        (void)entity;
        ++count;
    }
    return count;
}

void probeRegisterReflection(stok::TypeRegistry &registry) {
    registry.registerComponent<ProbeComponent>("probe.Component").field("value", &ProbeComponent::value).range(0, 1000);
}

const void *probeCVarRegistryAddress() {
    return &stok::CVarRegistry::global();
}

int probeReadCVar(const char *name) {
    const auto info = stok::CVarRegistry::global().info(name);
    if (!info) {
        return -1;
    }
    const int64_t *value = std::get_if<int64_t>(&info->value);
    return value ? static_cast<int>(*value) : -1;
}

int64_t probeLogWarnings() {
    STOK_LOG_WARN(Core, "probe module writes one warning (expected by the shared engine test)");
    return stok::logCounts().warnings;
}

void probePublish(stok::EventBus &bus, int payload) {
    bus.publish(ProbeEvent{payload});
}

void probeSubscribe(stok::EventBus &bus, int *received) {
    gSubscription = bus.subscribe<ProbeEvent>([received](const ProbeEvent &event) { *received += event.payload; });
}

void probeUnsubscribe() {
    gSubscription = {};
}

std::string probeMakeString() {
    return std::string(200, 'p'); // longer than any small-string buffer: heap allocated here
}

void probeAppend(std::vector<int> &values) {
    for (int i = 0; i < 1000; ++i) {
        values.push_back(i);
    }
}
