# 114 Engine SDK

Status: accepted (Task 12.4)

- The SDK is `cmake --install build/release --prefix <sdk>`: `bin/` (player, editor, cooker, engine and dependency DLLs, `engine_assets`, `templates`), `include/` (stok, plus the glm, EnTT and imgui headers the public API pulls in), `lib/` (`stok_engine.lib`, `imgui.lib`) and `lib/cmake/Stokbrot`.
- The package file is hand-written (an imported `stok::engine`, no transitive `find_package`), so a game needs nothing but the SDK folder. `stok_add_game_module()` builds a module DLL into `<sdk>/bin`, where the player and editor look for it.
- Release only (Tracy off, so `stok/core/profile.hpp` pulls no Tracy header). Template `game_code` carries a module skeleton; `{{ident}}` in templates is the project name as an identifier.
