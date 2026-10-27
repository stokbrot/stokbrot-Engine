# 117 Behaviour components (`stok/game.hpp`)

Status: accepted (Task G1)

- Game code includes one header, `stok/game.hpp`. A component struct may have member hooks `start`, `earlyUpdate`, `update`, `frame`, `event` (C++20 concepts detect them); `STOK_COMPONENT(Type, fields...)` registers it as `<project>.Type` (compile definition `STOK_MODULE_NAME`) with one system per hook that exists. A struct without hooks stays plain data.
- `game::Entity` is a value handle (World pointer + entt id, plus the Transform pool a loop hands in). Transform helpers read the component directly, no call into the DLL. The old façade and `systems.add` stay; fps_game is unchanged.
- Cost: the hook systems are the same tight `view<T>().each()` loop a person writes. Measured with the `(slow)` test (100k entities, MSVC /O2 /Ob1): hook 7.7 ms against 9.7 ms for a hand-written glm system (5 ticks). MSVC at /Ob1 does not inline the hook through the loop on its own, hence `[[msvc::forceinline_calls]]` on the call and a hand-expanded `rotate` (glm calls stayed calls). The test asserts hook <= 1.05 x hand-written.
- `logic lives in systems` is relaxed: logic may live in member functions of components, the systems still run them; cross-entity logic stays in systems or a manager component.
