# 115 Module parts

Status: accepted (Task U7)

- A game module is several `.cpp` files. Each registers itself with a namespace-scope `stok::ModulePart part{registerTypes, registerSystems};` (`stok/game/module_parts.hpp`); `module.cpp` is one `STOK_DEFINE_GAME_MODULE` line using `ModulePart::registerAllTypes/registerAllSystems`.
- The part list is a function-local static inside the module DLL, so static-init order across files does not matter and each DLL has its own list.
- The template CMake globs `src/*.cpp` (`CONFIGURE_DEPENDS`), so a new file needs no edit of `module.cpp` or CMake. Code > New Component writes such a file.
