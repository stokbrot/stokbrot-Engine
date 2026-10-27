# 119 One project kind

Status: accepted (Task H1)

- There is one project template, `templates/default`: camera, sun, input map and the code scaffold (`code/`, an empty `module.cpp`, `settings.gameModule` set). The project browser no longer asks for a template; `empty` and `game_code` stay as aliases on the command line.
- Older projects get the scaffold on demand: `addCodeScaffold` runs when New Component or Build finds no `code/` or `gameModule`; it keeps files that exist.
- A project whose `code/src` holds only `module.cpp` is not built on open, and `stok_cooker export` ships without its unbuilt module (a warning). No sample component: the generator writes one when needed.
