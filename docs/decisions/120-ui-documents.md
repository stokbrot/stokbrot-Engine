# 120 UI documents without hand work

Status: accepted (Task H3)

- The engine ships a default font: `engine_assets/ui/fonts/` (Lilita One, OFL, `LICENSE.txt`). `UiRuntime` loads `engine://ui/fonts` first, then `project://ui/fonts`, so text shows with no setup and a project font still adds or replaces by family name.
- Assets panel > **Create** (button, or right click on empty space): UI Document (name + Empty / Main Menu / HUD), Scene (File > New Scene) and C++ Component (Code > New Component). A UI document is written from `templates/ui/<kind>.rml|.rcss` (`{{name}}`) to `ui/<name>.rml` + `.rcss` and the `.rml` opens in the code editor. An existing name is refused.
- `ui/*.rml` shows as tiles ("UI") below the assets; double click opens the file. Not assets: no GUID, no cook. Stats `editor.ui_documents`, `editor.ui_documents_created`.
