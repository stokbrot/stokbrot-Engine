#pragma once

#include "stok/game/game_module.hpp"

#include <vector>

// Module parts (U7, decision 115): a game module made of several .cpp files that each register their own components and systems, so a new file
// never means editing a central list. Every file defines one part at namespace scope; module.cpp hands the collected lists to the module:
//
//   // code/src/door.cpp
//   static void registerTypes(stok::TypeRegistry &types) { types.registerComponent<Door>("mygame.Door").field(...); }
//   static void registerSystems(stok::SystemRegistrar &systems) { systems.add(stok::Stage::PostSimulation, "door", ...); }
//   static stok::ModulePart part{registerTypes, registerSystems};      // either function may be null
//
//   // code/src/module.cpp (once)
//   STOK_DEFINE_GAME_MODULE("mygame", stok::ModulePart::registerAllTypes, stok::ModulePart::registerAllSystems, nullptr)
//
// The parts live in the module's own library (the list is a function-local static of an inline function, not exported), so a hot reload starts
// with an empty list again. The order between files is the order the library's static initialisers ran: do not depend on it.

namespace stok {

class ModulePart {
  public:
    using TypesFunction = void (*)(TypeRegistry &);
    using SystemsFunction = void (*)(SystemRegistrar &);

    ModulePart(TypesFunction types, SystemsFunction systems) { list().push_back({types, systems}); }

    // The two functions for STOK_DEFINE_GAME_MODULE: call every part's function in turn.
    static void registerAllTypes(TypeRegistry &types) {
        for (const Entry &entry : list()) {
            if (entry.types) {
                entry.types(types);
            }
        }
    }
    static void registerAllSystems(SystemRegistrar &systems) {
        for (const Entry &entry : list()) {
            if (entry.systems) {
                entry.systems(systems);
            }
        }
    }

  private:
    struct Entry {
        TypesFunction types;
        SystemsFunction systems;
    };
    static std::vector<Entry> &list() {
        static std::vector<Entry> parts;
        return parts;
    }
};

} // namespace stok
