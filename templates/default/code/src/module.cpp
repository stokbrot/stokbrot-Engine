#include "stok/game/module_parts.hpp"

// The game module of {{name}}. Nothing to edit here: every file in code/src/ registers its own components and systems through a
// stok::ModulePart (see docs/TUTORIAL_CODE_FROM_SCRATCH.md), and Code > New Component... in the editor writes such a file for you.

STOK_DEFINE_GAME_MODULE("{{ident}}", stok::ModulePart::registerAllTypes, stok::ModulePart::registerAllSystems, nullptr)
