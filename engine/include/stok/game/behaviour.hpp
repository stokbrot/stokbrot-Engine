#pragma once

#include "stok/game/entity.hpp"
#include "stok/game/module_parts.hpp"
#include "stok/scene/reflection.hpp"

#include <concepts>
#include <string>
#include <string_view>
#include <type_traits>

// Behaviour components (decision 117). A component struct may have these optional member functions; STOK_COMPONENT adds ONE system per hook the
// struct really has, a plain loop over the component's storage (no virtual calls, no per-entity std::function), so it costs what a hand-written
// system costs:
//
//   void start(game::Entity self)                          once per instance before its first tick, and again after a code reload
//   void earlyUpdate(game::Entity self, float dt)          every fixed tick, stage PreSimulation (read input, set movement)
//   void update(game::Entity self, float dt)               every fixed tick, stage PostSimulation (most gameplay)
//   void frame(game::Entity self, float dt)                every rendered frame, stage Presentation (visuals, camera)
//   void event(game::Entity self, std::string_view name)   a game event was emitted with this entity as subject (game::emit / Entity::send)
//
// and an optional `static void describe(game::Describe<Type> &d)` for inspector tooltips and ranges: d.on("speed").tooltip("m/s").range(0, 10).
// `dt` is the tick length in the fixed hooks and the frame time in frame().
//
//   struct Spin {
//       float degreesPerSecond = 90.0f;
//       void update(game::Entity self, float dt) { self.rotateY(degreesPerSecond * dt); }
//   };
//   STOK_COMPONENT(Spin, degreesPerSecond)          // the fields the inspector and the .scene file know, by name; at most 32
//
// The component is named STOK_MODULE_NAME "." Type ("start.Spin"; STOK_MODULE_NAME is the CMake target name, set by stok_add_game_module). Use the
// macro at namespace scope with an unqualified type name. Inside a hook, destroying `self` is fine; destroying other entities or adding this
// component to others while iterating is as unsafe as in any entt loop (do it from a timer: self.after(0, ...)).

#ifndef STOK_MODULE_NAME
#define STOK_MODULE_NAME "game" // code built outside stok_add_game_module (unit tests)
#endif

namespace stok::game {

template <class T>
using Describe = ComponentBuilder<T>;

namespace detail {

template <class T>
concept HasStart = requires(T &c, Entity e) { c.start(e); };
template <class T>
concept HasEarlyUpdate = requires(T &c, Entity e, float dt) { c.earlyUpdate(e, dt); };
template <class T>
concept HasUpdate = requires(T &c, Entity e, float dt) { c.update(e, dt); };
template <class T>
concept HasFrame = requires(T &c, Entity e, float dt) { c.frame(e, dt); };
template <class T>
concept HasEvent = requires(T &c, Entity e, std::string_view n) { c.event(e, n); };
template <class T>
concept HasDescribe = requires(Describe<T> &d) { T::describe(d); };

template <class T>
void describe(Describe<T> &builder) {
    if constexpr (HasDescribe<T>) {
        T::describe(builder);
    } else {
        (void)builder;
    }
}

// The loop of every per-tick hook: `call(component, self)` for each entity that has T.
template <class T, class Call>
STOK_FORCE_INLINE void forEach(World &world, Call &&call) {
    auto view = world.registry().view<T>();
    Entity::TransformPool *transforms = &world.registry().storage<Transform>();
    if constexpr (std::is_empty_v<T>) {
        T component{};
        for (const stok::Entity entity : view) {
            STOK_FORCE_INLINE_CALLS call(component, Entity(world, entity, transforms));
        }
    } else {
        for (auto [entity, component] : view.each()) {
            STOK_FORCE_INLINE_CALLS call(component, Entity(world, entity, transforms));
        }
    }
}

template <class T>
void runStart(World &world) {
    static const char key = 0;
    std::vector<uint32_t> &started = behaviourState(world, &key); // slot per entity index: the entity value + 1 when its start() ran
    auto view = world.registry().view<T>();
    for (const stok::Entity entity : view) {
        const size_t index = static_cast<size_t>(entt::to_entity(entity));
        if (started.size() <= index) {
            started.resize(std::max<size_t>(index + 1, started.size() * 2), 0);
        }
        const uint32_t mark = static_cast<uint32_t>(entt::to_integral(entity)) + 1u;
        if (started[index] == mark) {
            continue;
        }
        started[index] = mark;
        if constexpr (std::is_empty_v<T>) {
            T component{};
            component.start(Entity(world, entity));
        } else {
            view.template get<T>(entity).start(Entity(world, entity));
        }
    }
}

template <class T>
void ensureEventHandler(World &world) {
    static const char key = 0;
    std::vector<uint32_t> &flag = behaviourState(world, &key);
    if (!flag.empty()) {
        return;
    }
    flag.push_back(1);
    onAnyEvent(world, [&world](std::string_view name, EntityId subject) {
        if (subject == NO_ENTITY) {
            return;
        }
        const stok::Entity entity = static_cast<stok::Entity>(subject);
        if (!world.valid(entity)) {
            return;
        }
        if constexpr (std::is_empty_v<T>) {
            if (world.registry().all_of<T>(entity)) {
                T component{};
                component.event(Entity(world, entity), name);
            }
        } else if (T *component = world.registry().try_get<T>(entity)) {
            component->event(Entity(world, entity), name);
        }
    });
}

// Adds the systems for the hooks T has. `typeName` is "Module.Type"; the registrar prefixes the module once more only for the system names.
template <class T>
void addSystems(SystemRegistrar &systems, const char *typeName) {
    const std::string base = std::string(std::string_view(typeName).substr(std::string_view(typeName).find('.') + 1));
    int hooks = 0;
    if constexpr (HasStart<T>) {
        ++hooks;
        systems.add(Stage::PreSimulation, base + ".start", [](World &world, const StageContext &) { runStart<T>(world); });
    }
    if constexpr (HasEvent<T>) {
        ++hooks;
        systems.add(Stage::PreSimulation, base + ".events", [](World &world, const StageContext &) { ensureEventHandler<T>(world); });
    }
    if constexpr (HasEarlyUpdate<T>) {
        ++hooks;
        systems.add(Stage::PreSimulation, base + ".earlyUpdate", [](World &world, const StageContext &context) {
            const float dt = static_cast<float>(context.dt);
            forEach<T>(world, [dt](T &component, Entity self) { STOK_FORCE_INLINE_CALLS component.earlyUpdate(self, dt); });
        });
    }
    if constexpr (HasUpdate<T>) {
        ++hooks;
        systems.add(Stage::PostSimulation, base + ".update", [](World &world, const StageContext &context) {
            const float dt = static_cast<float>(context.dt);
            forEach<T>(world, [dt](T &component, Entity self) { STOK_FORCE_INLINE_CALLS component.update(self, dt); });
        });
    }
    if constexpr (HasFrame<T>) {
        ++hooks;
        systems.add(Stage::Presentation, base + ".frame", [](World &world, const StageContext &context) {
            const float dt = static_cast<float>(context.dt);
            forEach<T>(world, [dt](T &component, Entity self) { STOK_FORCE_INLINE_CALLS component.frame(self, dt); });
        });
    }
    countBehaviourHooks(systems.world(), hooks);
}

} // namespace detail

} // namespace stok::game

// ---- STOK_COMPONENT: the field list is expanded by the macros below (generated for 0..32 fields, written for the MSVC preprocessor too)
#define STOK_COMPONENT_EXPAND_(x) x
#define STOK_COMPONENT_DEFINE_(Type, chain)                                                                                 \
    namespace {                                                                                                             \
    void stokRegisterTypes_##Type(::stok::TypeRegistry &types) {                                                            \
        auto builder = types.registerComponent<Type>(STOK_MODULE_NAME "." #Type);                                           \
        builder chain;                                                                                                      \
        ::stok::game::detail::describe<Type>(builder);                                                                      \
    }                                                                                                                       \
    void stokRegisterSystems_##Type(::stok::SystemRegistrar &systems) {                                                     \
        ::stok::game::detail::addSystems<Type>(systems, STOK_MODULE_NAME "." #Type);                                        \
    }                                                                                                                       \
    ::stok::ModulePart stokPart_##Type{stokRegisterTypes_##Type, stokRegisterSystems_##Type};                               \
    }

#define STOK_COMPONENT_0_(Type) STOK_COMPONENT_DEFINE_(Type, )
#define STOK_COMPONENT_CHAIN_1_(Type, a) .field(#a, &Type::a)
#define STOK_COMPONENT_CHAIN_2_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_1_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_3_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_2_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_4_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_3_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_5_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_4_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_6_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_5_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_7_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_6_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_8_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_7_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_9_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_8_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_10_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_9_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_11_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_10_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_12_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_11_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_13_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_12_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_14_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_13_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_15_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_14_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_16_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_15_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_17_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_16_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_18_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_17_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_19_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_18_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_20_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_19_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_21_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_20_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_22_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_21_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_23_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_22_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_24_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_23_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_25_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_24_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_26_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_25_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_27_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_26_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_28_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_27_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_29_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_28_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_30_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_29_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_31_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_30_(Type, __VA_ARGS__))
#define STOK_COMPONENT_CHAIN_32_(Type, a, ...) .field(#a, &Type::a) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_31_(Type, __VA_ARGS__))
#define STOK_COMPONENT_1_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_1_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_2_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_2_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_3_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_3_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_4_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_4_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_5_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_5_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_6_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_6_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_7_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_7_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_8_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_8_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_9_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_9_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_10_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_10_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_11_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_11_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_12_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_12_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_13_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_13_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_14_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_14_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_15_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_15_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_16_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_16_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_17_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_17_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_18_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_18_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_19_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_19_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_20_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_20_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_21_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_21_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_22_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_22_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_23_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_23_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_24_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_24_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_25_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_25_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_26_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_26_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_27_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_27_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_28_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_28_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_29_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_29_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_30_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_30_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_31_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_31_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_32_(Type, ...) STOK_COMPONENT_DEFINE_(Type, STOK_COMPONENT_EXPAND_(STOK_COMPONENT_CHAIN_32_(Type, __VA_ARGS__)))
#define STOK_COMPONENT_PICK_(_1,_2,_3,_4,_5,_6,_7,_8,_9,_10,_11,_12,_13,_14,_15,_16,_17,_18,_19,_20,_21,_22,_23,_24,_25,_26,_27,_28,_29,_30,_31,_32,_33, NAME, ...) NAME
#define STOK_COMPONENT(...) STOK_COMPONENT_EXPAND_(STOK_COMPONENT_PICK_(__VA_ARGS__, STOK_COMPONENT_32_,STOK_COMPONENT_31_,STOK_COMPONENT_30_,STOK_COMPONENT_29_,STOK_COMPONENT_28_,STOK_COMPONENT_27_,STOK_COMPONENT_26_,STOK_COMPONENT_25_,STOK_COMPONENT_24_,STOK_COMPONENT_23_,STOK_COMPONENT_22_,STOK_COMPONENT_21_,STOK_COMPONENT_20_,STOK_COMPONENT_19_,STOK_COMPONENT_18_,STOK_COMPONENT_17_,STOK_COMPONENT_16_,STOK_COMPONENT_15_,STOK_COMPONENT_14_,STOK_COMPONENT_13_,STOK_COMPONENT_12_,STOK_COMPONENT_11_,STOK_COMPONENT_10_,STOK_COMPONENT_9_,STOK_COMPONENT_8_,STOK_COMPONENT_7_,STOK_COMPONENT_6_,STOK_COMPONENT_5_,STOK_COMPONENT_4_,STOK_COMPONENT_3_,STOK_COMPONENT_2_,STOK_COMPONENT_1_, STOK_COMPONENT_0_, 0)(__VA_ARGS__))
