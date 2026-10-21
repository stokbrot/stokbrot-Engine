# 027 - Own `stok::TypeRegistry` for reflection

Decision: components are described by our own registry (member pointers, a closed set of field types, attributes such as range/tooltip/hidden), not by `entt::meta`.
Why: serialization, the editor inspector and game modules need a small, stable, public API with attributes and diagnostics we control; the field-type set stays closed so files are validated. Rejected: entt::meta (generic, no attribute/diagnostic model, ties the public API to EnTT internals).
Consequence: implemented in Task 4.4; serialization (4.5a) is driven only by this registry, and game-defined components (4.7) register themselves through it.
